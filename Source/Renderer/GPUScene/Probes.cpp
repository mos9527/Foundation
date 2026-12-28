/**
 * @file
 * @brief Resolve probe lighting and partition corner weights for hardware interpolation.
 * A separable weight tensor fits in one trilinear fetch. SeparableGroup tests a sufficient
 * condition for this to hold across the entire cell.
 *
 * @note References:
 *  - Tensors of Nonnegative Rank Two, and Mixtures and Products in Two Graphical Models
 *    - https://arxiv.org/abs/1305.0539
 *    - https://arxiv.org/abs/1709.05276
 *  - Bilinear Accelerated Filter Approximation, on combining filter weights into texture fetches
 *    - https://josiahmanson.com/research/bilinear_accelerated/
 *  - GPU Gems 2, ch. 20, Fast Third-Order Texture Filtering
 *    - https://developer.nvidia.com/gpugems/gpugems2/part-iii-high-quality-rendering/chapter-20-fast-third-order-texture-filtering
 */

#include <Core/JobSystem.hpp>
#include <Math/Quantize.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <glm/gtc/packing.hpp>
#include "Details.hpp"
#include "ProbeVisibility.hpp"

static_assert(sizeof(GSProbeVolume) == 228 && sizeof(float3) == 12);

GPUScene::Result GPUScene::Upload(FProbeVolume const& source, ProbeVolumeHandle& handle)
{
    if (!source.Valid())
        return Result::InvalidInput;
    auto& slots = mImpl->mProbeSlots;
    uint32_t i = 0;
    while (i < slots.size() && slots[i].version)
        ++i;
    if (i == slots.size())
        slots.emplace_back();
    auto& slot = slots[i];
    slot.volume = source;
    if (++mImpl->mProbeVersion == 0)
        ++mImpl->mProbeVersion;
    slot.version = mImpl->mProbeVersion;
    handle = {i, slot.version};
    return Result::Ready;
}

GPUScene::Result GPUScene::Query(ProbeVolumeHandle handle) const
{
    auto const& slots = mImpl->mProbeSlots;
    return handle.index < slots.size() && handle.version && slots[handle.index].version == handle.version
        ? Result::Ready
        : Result::InvalidHandle;
}

void GPUScene::Retire(ProbeVolumeHandle handle)
{
    // Committed copies remain live until replaced and retired on the GPU queue timelines.
    if (Query(handle) == Result::Ready)
        mImpl->mProbeSlots[handle.index] = {};
}

namespace
{
    // Compare the Unity APV lookup table and the per-corner validity masks that index it.
    // https://github.com/Unity-Technologies/Graphics/blob/09e812d2cbd497aa507fe67c07319cd9e384388c/Packages/com.unity.render-pipelines.core/Runtime/Lighting/ProbeVolume/ProbeVolumeConstantRuntimeResources.cs#L242-L262
    // https://github.com/Unity-Technologies/Graphics/blob/09e812d2cbd497aa507fe67c07319cd9e384388c/Packages/com.unity.render-pipelines.core/Editor/Lighting/ProbeVolume/ProbeGIBaking.Invalidation.cs#L167-L200
    // One byte per trilinear lookup, low byte first. Bits index x + 2y + 4z.
    // Cube, face splits (optionally splitting one face again), three skew
    // edges, four parallel edges, and the empty cell.
    constexpr uint32_t kPartitions[16] = {
        0xff,
        0xaa55, 0x882255, 0xaa4411,
        0xcc33, 0x884433, 0xcc2211,
        0xf00f, 0xa0500f, 0xf00a05,
        0x0c5022, 0x0ca011, 0xc00a11, 0xc00522,
        0xc0300c03, 0
    };
    constexpr uint64_t kOctantBytes = 0x0101010101010101ull;

    bool SeparableGroup(uint64_t masks)
    {
        // Compare opposite faces in all eight octants at once. A side that is
        // always empty or two identical sides give a fixed factor on this axis.
        // Two fixed factors leave just a 1D distribution under any octant blend.
        auto fixed = [masks](uint64_t low, int shift)
        {
            uint64_t a = masks & low, b = (masks >> shift) & low;
            return !a || !b || a == b;
        };
        return fixed(0x55 * kOctantBytes, 1) + fixed(0x33 * kOctantBytes, 2) +
               fixed(0x0f * kOctantBytes, 4) >= 2;
    }

    // Compare Fast Probe-Leaking Elimination Using Mask Decomposition. We test each partition
    // for exact separability under any blend of the eight octant masks in this cell.
    // https://link.springer.com/article/10.1007/s00371-022-02576-1
    uint32_t ProbePartition(uint64_t masks)
    {
        if (!masks) return 15;
        // Try the fewest lookups first. The skew edges omit two opposite
        // corners, so require full coverage as well as separability.
        for (uint32_t id : {0u, 1u, 4u, 7u, 2u, 3u, 5u, 6u, 8u, 9u, 10u, 11u, 12u, 13u})
        {
            uint64_t remaining = masks;
            for (uint32_t groups = kPartitions[id]; groups; groups >>= 8)
            {
                uint64_t group = remaining & ((groups & 255u) * kOctantBytes);
                if (!SeparableGroup(group)) break;
                remaining ^= group;
            }
            if (!remaining) return id;
        }
        return 14; // Four edges can represent arbitrary weights.
    }

    struct Lighting
    {
        float3 sky[4]{};
        float3 product[9][9]{};
        float3 sun{}, direction{};
        uint32_t suns{};
    };

    void Basis(float3 d, float* y)
    {
        float x = d.x, b = d.y, z = d.z;
        y[0] = .2820947918f;
        y[1] = .4886025119f * b;
        y[2] = .4886025119f * z;
        y[3] = .4886025119f * x;
        y[4] = 1.092548431f * x * b;
        y[5] = 1.092548431f * b * z;
        y[6] = .3153915653f * (3 * z * z - 1);
        y[7] = 1.092548431f * x * z;
        y[8] = .5462742153f * (x * x - b * b);
    }
    float Cosine(int k) { return !k ? 1.f : k < 4 ? 2.f / 3.f : .25f; }

    Lighting PrepareLighting(Span<const GSLight> lights, Array<float3, 9> const& sh, bool mapped)
    {
        Lighting l{};
        auto& env = lights[0];
        auto tint = env.color * env.power;
        mapped &= (env.flags & to_integer(GSLightFlagsBits::EnvironmentMap)) != 0;
        float angle = radians(env.params.x), sn = sin(angle), cs = cos(angle);
        // Gauss-Legendre x periodic quadrature integrates the degree-six triple SH product exactly.
        // Invert the nonzero L0..L2 convolution factors in Foundation's environment cache.
        constexpr float nodes[] = {-.861136312f, -.339981044f, .339981044f, .861136312f};
        constexpr float weights[] = {.347854845f, .652145155f, .652145155f, .347854845f};
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 8; j++)
            {
                float phi = pi<float>() * .25f * j, z = nodes[i], r = sqrt(1 - z * z);
                float3 d(r * cos(phi), r * sin(phi), z);
                float a[9], b[9];
                Basis(d, a);
                Basis({cs * d.x + sn * d.z, d.y, cs * d.z - sn * d.x}, b);
                float3 sky(1);
                if (mapped)
                {
                    sky = float3(0);
                    for (int k = 0; k < 9; k++)
                        sky += sh[k] * (b[k] / Cosine(k));
                }
                sky *= tint * (weights[i] * pi<float>() * .25f);
                for (int k = 0; k < 4; k++)
                    l.sky[k] += sky * a[k];
                for (int k = 0; k < 9; k++)
                    for (int m = 0; m < 9; m++)
                        l.product[k][m] += sky * (a[k] * a[m] * Cosine(k));
            }
        for (auto& light : lights)
            if (GSLightTypeCPU(light) == kGSLightTypeDirectional)
            {
                l.suns++;
                l.sun = light.color * light.power;
                if (length(light.direction) > 0)
                    l.direction = normalize(light.direction);
            }
        return l;
    }

    // Sloan, Kautz and Snyder, Precomputed Radiance Transfer (2002), sec. 8 on neighborhood transfer.
    // Relightable probes store four bounced sky columns and optional responses along the sun arc.
    // https://cseweb.ucsd.edu/~ravir/6998/papers/p527-sloan.pdf
    // https://jankautz.com/publications/prtSIG02.pdf
    bool Resolve(FProbeVolume const& v, Lighting const& l, FProbeSH* dst, JobSystem* jobs, bool* projected = nullptr)
    {
        const bool hasSun = !v.sun.empty() && l.suns == 1 && length(l.direction) > .99f;
        int index = 0;
        float f = 0;
        if (hasSun)
        {
            // For another approach to volumetric relighting, see the Quantum Break SIGGRAPH 2015 notes.
            // https://advances.realtimerendering.com/s2015/SIGGRAPH_2015_Remedy_Notes.pdf
            // Only the bounce lookup is constrained. Direct lighting still uses the authored direction.
            float angle = v.ProjectSunAngle(l.direction);
            if (projected && distance(l.direction, v.SunDirection(angle)) > .0001f)
                *projected = true;
            float coord = clamp(2.f + angle * 2.f / v.sunHalfArc, 0.f, 4.f);
            index = std::min(int(coord), 3);
            f = coord - index;
        }
        auto resolve = [&](size_t begin, size_t end)
        {
            for (size_t i = begin; i < end; i++)
            {
                auto& t = v.transfer[i];
                FProbeSH out{};
                float visibility[9];
                for (int j = 0; j < 9; j++)
                    visibility[j] = unpackHalf1x16(t.sky[j]);
                for (int k = 0; k < 9; k++)
                {
                    float3 direct(0);
                    for (int j = 0; j < 9; j++)
                        direct += l.product[k][j] * visibility[j];
                    for (int c = 0; c < 3; c++)
                    {
                        int j = 3 * k + c;
                        float h = unpackHalf1x16(v.probes[i].rgb[j]) + direct[c];
                        for (int a = 0; a < 4; a++)
                            h += l.sky[a][c] * unpackHalf1x16(t.bounce[a][j]);
                        if (hasSun)
                            h += l.sun[c] *
                                mix(unpackHalf1x16(v.sun[i].response[index][j]),
                                    unpackHalf1x16(v.sun[i].response[index + 1][j]), f);
                        out.rgb[j] = packHalf1x16(clamp(h, -65504.f, 65504.f));
                    }
                }
                dst[i] = out;
            }
        };
        if (jobs && jobs->GetWorkerCount() && v.probes.size() >= 512)
            jobs->Wait(jobs->ParallelFor("Relight probes", v.probes.size(), 128,
                                         [&](size_t begin, size_t end, JobContext&) { resolve(begin, end); }));
        else
            resolve(0, v.probes.size());
        return v.sun.empty() || hasSun;
    }
} // namespace

bool GPUScene::FreezeProbes(FProbeVolume& volume, Span<const GSLight> probeLights) const
{
    if (!volume.Valid() || mCommittedLights.empty())
        return false;
    if (volume.transfer.empty())
        return true;
    if (probeLights.empty())
        probeLights = mCommittedLights;
    auto lighting = PrepareLighting(probeLights, mEnvSHCoeffs, HasEnvironmentMap());
    Vector<FProbeSH> frozen(volume.probes.size(), GLOBAL_ALLOC);
    if (!Resolve(volume, lighting, frozen.data(), mImpl->mJobs))
        return false;
    volume.probes = std::move(frozen);
    volume.transfer.clear();
    volume.sun.clear();
    volume.sunHalfArc = 0;
    volume.sunCenter = volume.sunTangent = float3(0);
    volume.sourceHash = 0;
    return true;
}

namespace
{
    // A tile covers three cells. The coarse lattice duplicates its boundary probes
    // just like the adaptive bricks, so no linear footprint can cross an atlas seam.
    uint3 CoarseTiles(FProbeVolume const& v) { return (v.grid.counts + 1u) / 3u; }
    uint32_t Product(uint3 n) { return n.x * n.y * n.z; }
    uint32_t Linear(uint3 p, uint3 n) { return p.x + n.x * (p.y + n.y * p.z); }
    uint3 Unflatten(uint32_t i, uint3 n) { return {i % n.x, i / n.x % n.y, i / (n.x * n.y)}; }

    FProbeBrick TileIndices(FProbeVolume const& v, uint32_t tile)
    {
        auto dims = CoarseTiles(v);
        if (tile >= Product(dims))
            return v.bricks[tile - Product(dims)];
        uint3 origin = 3u * Unflatten(tile, dims);
        FProbeBrick b;
        for (uint32_t i = 0; i < 64; ++i)
        {
            uint3 p = min(origin + Unflatten(i, uint3(4)), v.grid.counts - 1u);
            b.index[i] = Linear(p, v.grid.counts);
        }
        return b;
    }

    void PackSkyTile(uint16_t* sky, uint3 extent, uint32_t tile, FProbeVolume const& v, FProbeBrick const& b)
    {
        const uint32_t stride = Product(extent);
        const uint3 origin = Unflatten(tile, extent / 4u) * 4u;
        for (uint32_t i = 0; i < 64; ++i)
        {
            uint32_t texel = Linear(origin + Unflatten(i, uint3(4)), extent);
            auto const& sh = v.transfer[b.index[i]].sky;
            std::copy_n(sh, 4, sky + size_t(texel) * 4);
            std::copy_n(sh + 4, 4, sky + (size_t(stride) + texel) * 4);
            sky[size_t(stride) * 8 + texel] = sh[8];
        }
    }

    // Duplicate shared probes bit for bit, even when the adjacent tile contains much brighter probes.
    void PackTile(uint32_t* l0, uint16_t* bands, uint3 extent, uint32_t tile, FProbeBrick const& b, FProbeSH const* sh)
    {
        const uint32_t stride = Product(extent);
        const uint3 origin = Unflatten(tile, extent / 4u) * 4u;
        for (uint32_t i = 0; i < 64; ++i)
        {
            auto const& value = sh[b.index[i]];
            uint32_t texel = Linear(origin + Unflatten(i, uint3(4)), extent);
            l0[texel] = quantizeRGB9E5({unpackHalf1x16(value.rgb[0]), unpackHalf1x16(value.rgb[1]),
                                         unpackHalf1x16(value.rgb[2])});
            for (size_t plane = 0; plane < 6; ++plane)
                std::copy_n(value.rgb + 3 + 4 * plane, 4, bands + (plane * stride + texel) * 4);
        }
    }

    uint32_t ProbeOctantAt(FProbeVolume const& v, uint3 p, uint32_t scale, uint32_t tap)
    {
        const uint3 dims = v.grid.counts - 1u;
        if (any(greaterThanEqual(p, dims * scale))) return ~0u;
        uint32_t cell = Linear(p / scale, dims);
        if (scale != 1)
        {
            uint32_t brick = v.cells[cell];
            if (scale == 9 && brick != ~0u)
                brick = v.children[27 * brick + Linear(p / 3u % 3u, uint3(3))];
            if (brick == ~0u) return ~0u;
            cell = uint32_t(v.cells.size()) + 27 * brick + Linear(p % 3u, uint3(3));
        }
        return v.cellVisibility[cell][tap];
    }

    // An empty or partial mask gets three four-bit faces. A full opposite face gets one mask and four edge bits.
    uint32_t ProbeRecovery(FProbeVolume const& v, uint3 p, uint32_t scale, uint32_t o, uint32_t mask)
    {
        constexpr uint32_t low[] = {0x55, 0x33, 0x0f};
        uint32_t faces = 0;
        for (uint32_t a = 0; a < 3; ++a)
        {
            uint32_t bit = 1u << a;
            bool high = (o & bit) != 0;
            if (mask & (high ? low[a] ^ 255u : low[a])) continue;
            auto q = p;
            q[a] = high ? p[a] + 1 : p[a] - 1;
            uint32_t neighbor = ProbeOctantAt(v, q, scale, o ^ bit);
            if (neighbor == ~0u) continue;
            uint32_t face = (high ? neighbor : neighbor >> bit) & low[a];
            if (std::popcount(mask) < 4)
            {
                if (a == 0) face = (face | (face >> 1)) & 0x33;
                if (a < 2) face = (face | (face >> 2)) & 0x0f;
                faces |= face << (4 * a);
                continue;
            }
            uint32_t shared = high ? face << bit : face;
            uint32_t edges = 0;
            for (uint32_t b = 0; b < 3; ++b)
            {
                if (a == b) continue;
                uint32_t other = 1u << b;
                auto diagonal = q;
                diagonal[b] = (o & other) ? q[b] + 1 : q[b] - 1;
                uint32_t d = ProbeOctantAt(v, diagonal, scale, o ^ bit ^ other);
                if (d == ~0u) continue;
                if (shared)
                {
                    // A projected lookup may turn the corner only from a blind face.
                    if (!d) edges |= other;
                }
                else if (!neighbor)
                {
                    // Two possible diagonals, two probes on each common edge.
                    uint32_t first = ~o & (bit | other), last = first | (7u ^ bit ^ other);
                    uint32_t pair = ((d >> first) & 1u) | (((d >> last) & 1u) << 1);
                    edges |= pair << (2 * (b - uint32_t(b > a)));
                }
            }
            return shared | (edges << 8);
        }
        return faces;
    }
}

Vector<uint32_t> PackProbeVisibility(FProbeVolume const& v)
{
    Vector<uint32_t> words(v.cellVisibility.size() * kProbeVisibilityWords, 0u, GLOBAL_ALLOC);
    if (words.empty()) return words;
    auto pack = [&](uint32_t cell, uint3 p, uint32_t scale)
    {
        auto const& masks = v.cellVisibility[cell];
        auto dst = words.data() + kProbeVisibilityWords * cell;
        std::memcpy(dst, masks.data(), sizeof(masks));
        uint64_t packed = std::bit_cast<uint64_t>(masks);
        if (packed == UINT64_MAX) return;
        // A forward-corrected tap can be outside the filter footprint. Match HasEmptyOctant.
        bool canBeEmpty = std::ranges::find(masks, 0) != masks.end();
        bool uniform = packed == masks[0] * kOctantBytes;
        for (uint32_t o = 0; o < 8; ++o)
        {
            uint32_t mask = canBeEmpty ? 0 : masks[o];
            if (!canBeEmpty && !uniform && std::popcount(mask) < 4) continue;
            uint32_t recovery = ProbeRecovery(v, p, scale, o, mask);
            dst[2 + o / 4] |= (recovery & 255u) << (8 * (o % 4));
            dst[4] |= (recovery >> 8) << (4 * o);
        }
    };
    const uint3 dims = v.grid.counts - 1u;
    const uint32_t base = uint32_t(v.cells.size());
    for (uint32_t i = 0; i < base; ++i)
    {
        auto p = Unflatten(i, dims);
        pack(i, p, 1);
        uint32_t brick = v.cells[i];
        if (brick == ~0u) continue;
        for (uint32_t j = 0; j < 27; ++j)
        {
            auto q = 3u * p + Unflatten(j, uint3(3));
            pack(base + 27 * brick + j, q, 3);
            if (v.children.empty()) continue;
            uint32_t child = v.children[27 * brick + j];
            if (child == ~0u) continue;
            for (uint32_t k = 0; k < 27; ++k)
                pack(base + 27 * child + k, 3u * q + Unflatten(k, uint3(3)), 9);
        }
    }
    return words;
}

bool GPUScene::Details::PrepareProbes(GPUSceneTables const& tables, UpdateResult& res, ProbeAtlasPacking& atlas)
{
    Span<const GSLight> lights = tables.probeLights.empty() ? Span<const GSLight>(tables.lights) : tables.probeLights;
    auto const& previous = owner.mLastUpdateResult;
    uint64_t layout = tables.probeVolumes.empty() ? 0 : FNV1a64(tables.probeVolumes);
    bool dynamic = false, sun = false;
    for (auto h : tables.probeVolumes)
    {
        CHECK_MSG(owner.Query(h) == Result::Ready, "Invalid probe volume handle");
        auto& v = mProbeSlots[h.index].volume;
        dynamic |= !v.transfer.empty();
        sun |= !v.sun.empty();
    }
    CHECK(tables.probeBlendDistances.empty() || tables.probeBlendDistances.size() == tables.probeVolumes.size());
    res.probeHash = tables.probeBlendDistances.empty()
        ? layout
        : FNV1a64CombineBytes(layout, tables.probeBlendDistances.data(),
                              tables.probeBlendDistances.size() * sizeof(float));
    if (dynamic)
    {
        res.probeHash = FNV1a64CombineBytes(res.probeHash, &lights[0], sizeof(GSLight));
        res.probeHash = FNV1a64CombineBytes(res.probeHash, owner.mEnvSHCoeffs.data(), sizeof(owner.mEnvSHCoeffs));
        res.probeHash = FNV1a64Combine(res.probeHash, owner.HasEnvironmentMap());
        if (sun)
            for (auto& l : lights)
                if (GSLightTypeCPU(l) == kGSLightTypeDirectional)
                    res.probeHash = FNV1a64CombineBytes(res.probeHash, &l, sizeof(l));
    }
    if (res.probeHash == previous.probeHash && tables.probeVolumes.size() == previous.probeVolumes.count)
    {
        res.probeVolumes = previous.probeVolumes;
        res.probeSunOutOfRange = previous.probeSunOutOfRange;
        res.probeSunUnavailable = previous.probeSunUnavailable;
        return false;
    }
    if (tables.probeVolumes.empty())
        return true;

    uint64_t tiles = 0;
    for (auto h : tables.probeVolumes)
    {
        auto const& v = mProbeSlots[h.index].volume;
        tiles += Product(CoarseTiles(v)) + v.bricks.size();
    }
    uint32_t side = 1;
    while (uint64_t(side) * side * side < tiles) ++side;
    atlas.extent = uint3(side, side, uint32_t((tiles + side * side - 1) / (side * side))) * 4u;
    CHECK_MSG(uint64_t(atlas.extent.x) * atlas.extent.y * atlas.extent.z <= UINT32_MAX / 8,
              "Probe atlas exceeds the upload address space");
    atlas.l0.resize(Product(atlas.extent));
    atlas.bands.resize(size_t(Product(atlas.extent)) * 24);
    atlas.hasSky = dynamic;
    if (dynamic && (layout != mProbeLayoutHash || tables.probeVolumes.size() != mProbeRows.size()))
        atlas.sky.resize(size_t(Product(atlas.extent)) * 9, 0);
    Lighting lighting{};
    if (dynamic)
        lighting = PrepareLighting(lights, owner.mEnvSHCoeffs, owner.HasEnvironmentMap());
    uint32_t base = 0;
    Vector<FProbeSH> resolved(mAllocator);
    for (auto h : tables.probeVolumes)
    {
        auto const& v = mProbeSlots[h.index].volume;
        auto sh = v.probes.data();
        if (!v.transfer.empty())
        {
            resolved.resize(v.probes.size());
            res.probeSunUnavailable |= !Resolve(v, lighting, resolved.data(), mJobs, &res.probeSunOutOfRange);
            sh = resolved.data();
        }
        uint32_t count = Product(CoarseTiles(v)) + uint32_t(v.bricks.size());
        auto pack = [&](size_t begin, size_t end)
        {
            for (uint32_t i = uint32_t(begin); i < end; ++i)
            {
                auto indices = TileIndices(v, i);
                PackTile(atlas.l0.data(), atlas.bands.data(), atlas.extent, base + i, indices, sh);
                if (!atlas.sky.empty() && !v.transfer.empty())
                    PackSkyTile(atlas.sky.data(), atlas.extent, base + i, v, indices);
            }
        };
        if (mJobs && count >= 16)
            mJobs->Wait(mJobs->ParallelFor("Pack probe atlas", count, 8,
                                            [&](size_t begin, size_t end, JobContext&) { pack(begin, end); }));
        else
            pack(0, count);
        base += count;
    }
    return true;
}

void GPUScene::Details::ResizeProbeAtlas(uint3 extent, bool sky)
{
    // Descriptors referenced by submitted views must survive layout changes.
    std::erase_if(mRetiredProbeAtlases, [&](ProbeAtlasImages const& a)
    {
        if (!mUploadRetirement.IsComplete(a.checkpoint)) return false;
        for (auto slot : a.Slots()) mTexture3DPool.Free(slot);
        return true;
    });
    uint32_t count = extent.x ? (sky ? 10u : 7u) : 0;
    if (extent == mProbeAtlasExtent && count == mProbeAtlasImages.count) return;
    if (mProbeAtlasExtent.x)
    {
        mProbeAtlasImages.checkpoint = mUploadRetirement.Checkpoint();
        mRetiredProbeAtlases.push_back(mProbeAtlasImages);
    }
    mProbeAtlasInitialized = false;
    mProbeAtlasExtent = extent;
    mProbeAtlasImages.count = count;
    if (!extent.x) return;

    mTexture3DPool.Reserve(mTexture3DPool.GetStats().activeBindings + count);
    for (uint32_t i = 0; i < count; ++i)
    {
        auto format = i == 0 ? RHIResourceFormat::E5B9G9R9Ufloat
                    : i == 9 ? RHIResourceFormat::R16SignedFloat
                             : RHIResourceFormat::R16G16B16A16SignedFloat;
        auto texture = mDevice->CreateTexture({
            .resource = {.userData = GPUScene::kTextureAllocationTag},
            .dimension = RHITextureDimension::E3D,
            .usage = RHITextureUsageBits::TransferDestination | RHITextureUsageBits::SampledImage,
            .extent = extent, .format = format});
        texture->DebugSetObjectName(Format("Probe SH atlas {}", i).c_str());
        auto view = texture->CreateTextureView({.format = format, .dimension = RHITextureDimension::E3D,
                                                .range = RHITextureSubresourceRange::Create()});
        mProbeAtlasImages.slots[i] = mTexture3DPool.Allocate(std::move(texture), std::move(view));
    }
}

void GPUScene::UploadProbeAtlas(RHICommandList* cmd)
{
    if (mImpl->mProbeAtlasUploads.empty()) return;
    mImpl->CopyTextureUploads(cmd, mImpl->mProbeStaticUploads);
    mImpl->CopyTextureUploads(cmd, mImpl->mProbeAtlasUploads);
    mImpl->mProbeAtlasInitialized = true;
}

void GPUScene::Details::CommitProbes(GPUSceneTables const& tables, UpdateResult& res, ProbeAtlasPacking const& atlas)
{
    uint64_t layout = tables.probeVolumes.empty() ? 0 : FNV1a64(tables.probeVolumes);
    if (!mProbeAtlasStaging)
    {
        mProbeVolumes = ConstructUnique<UploadGPUPagedBuffer<GSProbeVolume>>(
            mAllocator, mDevice, mAllocator, mUploadRetirement, 65536u, "Probe Volumes");
        mProbeAtlasStaging = ConstructUnique<UploadGPUPagedBuffer<uint32_t>>(
            mAllocator, mDevice, mAllocator, mUploadRetirement, 65536u, "Probe atlas staging");
        mProbeSpatial = ConstructUnique<UploadGPUPagedBuffer<uint32_t>>(mAllocator, mDevice, mAllocator,
                                                                        mUploadRetirement, 65536u, "Probe spatial data");
    }
    uint32_t count = uint32_t(tables.probeVolumes.size());
    bool rebuild = layout != mProbeLayoutHash || count != mProbeRows.size();
    if (rebuild)
    {
        mProbeSpatial->BeginUpdate();
        mProbeStaticUploads.clear();
        mProbeRows.resize(count);
        mProbeLayoutHash = layout;
    }
    // Multiple edits may arrive before a draw. Only the latest atlas needs uploading.
    mProbeAtlasUploads.clear();
    ResizeProbeAtlas(atlas.extent, atlas.hasSky);
    mProbeAtlasStaging->BeginUpdate();
    uint32_t stride = Product(atlas.extent);
    auto stage = [&](uint32_t plane, const void* pixels, size_t bytes)
    {
        // Spatial pages and their pending copies survive a relight before the first draw.
        bool fixed = plane >= 7;
        auto& pages = fixed ? *mProbeSpatial : *mProbeAtlasStaging;
        auto [data, first] = pages.AllocateMore(uint32_t(bytes / 4), 4);
        std::memcpy(data, pixels, bytes);
        auto src = pages.Resolve(first);
        CHECK(src.offset <= UINT32_MAX);
        auto texture = mTexture3DPool.GetResource(mProbeAtlasImages.slots[plane]);
        auto& uploads = fixed ? mProbeStaticUploads : mProbeAtlasUploads;
        uploads.push_back({texture, src.buffer, mProbeAtlasInitialized,
            {.srcBufferOffset = uint32_t(src.offset), .dstLayer = {.aspect = RHITextureAspectFlagBits::Color},
             .extent = atlas.extent}});
    };
    if (stride)
    {
        stage(0, atlas.l0.data(), size_t(stride) * 4);
        for (uint32_t plane = 0; plane < 6; ++plane)
            stage(1 + plane, atlas.bands.data() + size_t(plane) * stride * 4, size_t(stride) * 8);
    }
    if (!atlas.sky.empty())
    {
        stage(7, atlas.sky.data(), size_t(stride) * 8);
        stage(8, atlas.sky.data() + size_t(stride) * 4, size_t(stride) * 8);
        stage(9, atlas.sky.data() + size_t(stride) * 8, size_t(stride) * 2);
    }
    uint32_t partitionLUT = ~0u;
    if (rebuild && count)
    {
        auto [data, first] = mProbeSpatial->AllocateMore(256 + std::size(kPartitions));
        partitionLUT = first;
        for (uint32_t mask = 0; mask < 256; ++mask)
            data[mask] = kPartitions[ProbePartition(mask)];
        std::copy_n(kPartitions, std::size(kPartitions), data + 256);
    }
    uint32_t base = 0;
    auto [rows, offset] = mProbeVolumes->Allocate(count);
    res.probeVolumes = {offset, count};
    for (uint32_t i = 0; i < count; i++)
    {
        auto const& v = mProbeSlots[tables.probeVolumes[i].index].volume;
        auto& row = mProbeRows[i];
        if (rebuild)
        {
            auto const& g = v.grid;
            auto upload = [&](auto const& a)
            {
                if (a.empty())
                    return ~0u;
                auto bytes = a.size() * sizeof(a[0]);
                auto [data, first] = mProbeSpatial->AllocateMore(uint32_t(bytes / 4));
                std::memcpy(data, a.data(), bytes);
                return first;
            };
            row = {.origin = g.axes * g.lower, .extent = g.upper - g.lower,
                   .nx = g.counts.x, .ny = g.counts.y, .nz = g.counts.z,
                   .atlasBase = base, .atlasWidth = atlas.extent.x / 4u,
                   .atlasInvExtent = 1.f / float3(atlas.extent), .children = upload(v.children),
                   .cells = upload(v.cells), .bricks = upload(v.bricks),
                   .brickNeighbors = upload(v.brickNeighbors), .visibility = upload(PackProbeVisibility(v)),
                   .validityBits = upload(v.cellVisibility.empty() ? v.cellValidity : v.validity),
                   .partitionLUT = partitionLUT, .cellPartitions = ~0u,
                   .skyTextures = {~0u, ~0u, ~0u},
                   .samplePositions = mDevice->GetCapabilities().raytracingInline ? upload(v.samplePositions) : ~0u};
            if (!v.cellVisibility.empty())
            {
                uint32_t cells = uint32_t(v.cellVisibility.size());
                auto [data, first] = mProbeSpatial->AllocateMore((cells + 7) / 8);
                row.cellPartitions = first;
                for (uint32_t j = 0; j < cells; j += 8)
                {
                    uint32_t packed = 0;
                    for (uint32_t k = 0; k < 8 && j + k < cells; ++k)
                        packed |= ProbePartition(std::bit_cast<uint64_t>(v.cellVisibility[j + k])) << (4 * k);
                    data[j / 8] = packed;
                }
            }
            if (!v.transfer.empty())
                std::copy_n(mProbeAtlasImages.slots + 7, 3, row.skyTextures);
            std::copy_n(mProbeAtlasImages.slots, 7, row.atlasTextures);
            // A shared probe may have several copies. Any copy represents the same sphere.
            Vector<uint32_t> addresses(v.probes.size(), ~0u, mAllocator);
            uint32_t tiles = Product(CoarseTiles(v)) + uint32_t(v.bricks.size());
            for (uint32_t tile = 0; tile < tiles; ++tile)
            {
                auto indices = TileIndices(v, tile);
                for (uint32_t k = 0; k < 64; ++k)
                    addresses[indices.index[k]] = (base + tile) * 64 + k;
            }
            row.probes = {upload(addresses), uint32_t(addresses.size())};
            base += tiles;
            const mat3 dual = transpose(inverse(g.axes));
            for (int a = 0; a < 3; ++a)
            {
                row.axes[a] = g.axes[a];
                row.dual[a] = float4(dual[a], 1.f / length(dual[a]));
            }
        }
        row.blendDistance = tables.probeBlendDistances.empty() ? 0.f : tables.probeBlendDistances[i];
        rows[i] = row;
    }
}

RHIBuffer* GPUScene::GetProbeSpatialBuffer() const
{
    return mImpl->mProbeSpatial ? mImpl->mProbeSpatial->GetPageTable() : nullptr;
}

RHIBuffer* GPUScene::GetProbeVolumeBuffer() const
{
    return mImpl->mProbeVolumes ? mImpl->mProbeVolumes->GetPageTable() : nullptr;
}

uint64_t GPUScene::GetBakeSourceKey() const
{
    auto const& s = mLastUpdateResult;
    return FNV1a64(s.instancesHash, s.materialsHash, s.lightsHash, s.emissiveClustersHash, mEnvMapIndex.index,
                   mEnvMapIndex.version, mImpl->mDynamicHistoryRevision, StaticMeshLODRevision());
}
