#include <Core/JobSystem.hpp>
#include <Math/Quantize.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <glm/gtc/packing.hpp>
#include "Details.hpp"

static_assert(sizeof(GSProbeVolume) == 216);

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

    bool Resolve(FProbeVolume const& v, Lighting const& l, FProbeSH* dst, JobSystem* jobs, bool* projected = nullptr)
    {
        const bool hasSun = !v.sun.empty() && l.suns == 1 && length(l.direction) > .99f;
        int index = 0;
        float f = 0;
        if (hasSun)
        {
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

bool GPUScene::FreezeProbes(FProbeVolume& volume) const
{
    if (!volume.Valid() || mCommittedLights.empty())
        return false;
    if (volume.transfer.empty())
        return true;
    auto lighting = PrepareLighting(mCommittedLights, mEnvSHCoeffs, HasEnvironmentMap());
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
    // Each 4^3 probe tile spans 3^3 cells, with two visibility samples per cell axis.
    uint3 MaskExtent(uint3 extent) { return (extent / 4u) * 6u; }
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

    // Coarse tiles can end mid-brick. Leave padded cells empty.
    void PackStaticTile(uint8_t* masks, uint16_t* sky, uint3 extent, uint32_t tile,
                        FProbeVolume const& v, uint32_t localTile, FProbeBrick const& b)
    {
        const uint32_t stride = Product(extent);
        const uint3 tilePos = Unflatten(tile, extent / 4u);
        const uint3 dims = CoarseTiles(v), gridCells = v.grid.counts - 1u;
        const bool coarse = localTile < Product(dims);
        const uint3 first = coarse ? Unflatten(localTile, dims) * 3u : uint3(0);
        const uint3 cells = coarse ? min(uint3(3), gridCells - first) : uint3(3);
        for (uint32_t i = 0; i < 64; ++i)
        {
            uint3 p = Unflatten(i, uint3(4));
            if (all(lessThan(p, cells)))
            {
                uint32_t mask = 0;
                for (uint32_t k = 0; k < 8; ++k)
                {
                    uint32_t index = b.index[Linear(p + Unflatten(k, uint3(2)), uint3(4))];
                    if (v.ProbeValid(index)) mask |= 1u << k;
                }
                const size_t cell = coarse ? Linear(first + p, gridCells) :
                    v.cells.size() + (localTile - Product(dims)) * 27u + Linear(p, uint3(3));
                const uint3 origin = tilePos * 6u + p * 2u;
                for (uint32_t j = 0; j < 8; ++j)
                {
                    uint3 q = origin + Unflatten(j, uint3(2));
                    masks[Linear(q, MaskExtent(extent))] =
                        uint8_t(v.cellVisibility.empty() ? mask : mask & v.cellVisibility[cell][j]);
                }
            }
            if (!v.transfer.empty())
            {
                uint32_t texel = Linear(tilePos * 4u + p, extent);
                auto const& sh = v.transfer[b.index[i]].sky;
                std::copy_n(sh, 4, sky + size_t(texel) * 4);
                std::copy_n(sh + 4, 4, sky + (size_t(stride) + texel) * 4);
                sky[size_t(stride) * 8 + texel] = sh[8];
            }
        }
    }

    // Keep each band's scale constant over the interpolation footprint. Filtering
    // per-probe ratios and multiplying by interpolated L0 would bias the result.
    uint32_t PackTile(uint32_t* dst, uint3 extent, uint32_t tile, FProbeBrick const& b, FProbeSH const* sh)
    {
        uint16_t peak[2]{};
        for (auto i : b.index)
            for (int j = 3; j < 27; ++j)
                peak[j >= 12] = std::max(peak[j >= 12], uint16_t(sh[i].rgb[j] & 0x7fff));
        float encode[2]{};
        for (int k = 0; k < 2; ++k)
            if (peak[k]) encode[k] = 127.f / unpackHalf1x16(peak[k]);
        const uint32_t stride = Product(extent);
        const uint3 origin = Unflatten(tile, extent / 4u) * 4u;
        for (uint32_t i = 0; i < 64; ++i)
        {
            auto const& value = sh[b.index[i]];
            uint32_t texel = Linear(origin + Unflatten(i, uint3(4)), extent);
            dst[texel] = quantizeRGB9E5({unpackHalf1x16(value.rgb[0]), unpackHalf1x16(value.rgb[1]),
                                         unpackHalf1x16(value.rgb[2])});
            for (uint32_t plane = 1; plane <= 6; ++plane)
            {
                uint32_t packed = 0;
                for (uint32_t c = 0; c < 4; ++c)
                {
                    uint32_t j = 3 + 4 * (plane - 1) + c;
                    float x = unpackHalf1x16(value.rgb[j]) * encode[j >= 12];
                    packed |= (uint32_t(int32_t(std::round(x))) & 255u) << (8 * c);
                }
                dst[size_t(plane) * stride + texel] = packed;
            }
        }
        return peak[0] | (uint32_t(peak[1]) << 16);
    }
}

bool GPUScene::Details::PrepareProbes(GPUSceneTables const& tables, UpdateResult& res, ProbeAtlasPacking& atlas)
{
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
        res.probeHash = FNV1a64CombineBytes(res.probeHash, &tables.lights[0], sizeof(GSLight));
        res.probeHash = FNV1a64CombineBytes(res.probeHash, owner.mEnvSHCoeffs.data(), sizeof(owner.mEnvSHCoeffs));
        res.probeHash = FNV1a64Combine(res.probeHash, owner.HasEnvironmentMap());
        if (sun)
            for (auto& l : tables.lights)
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
    CHECK_MSG(uint64_t(atlas.extent.x) * atlas.extent.y * atlas.extent.z <= UINT32_MAX / 4,
              "Probe atlas exceeds the upload address space");
    atlas.planes.resize(size_t(Product(atlas.extent)) * 7);
    atlas.scales.resize(tiles);
    atlas.hasSky = dynamic;
    if (layout != mProbeLayoutHash || tables.probeVolumes.size() != mProbeRows.size())
    {
        atlas.masks.resize(Product(MaskExtent(atlas.extent)), 0);
        if (dynamic) atlas.sky.resize(size_t(Product(atlas.extent)) * 9, 0);
    }
    Lighting lighting{};
    if (dynamic)
        lighting = PrepareLighting(tables.lights, owner.mEnvSHCoeffs, owner.HasEnvironmentMap());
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
                atlas.scales[base + i] = PackTile(atlas.planes.data(), atlas.extent, base + i, indices, sh);
                if (!atlas.masks.empty())
                    PackStaticTile(atlas.masks.data(), atlas.sky.data(), atlas.extent, base + i, v, i, indices);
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
    uint32_t count = extent.x ? (sky ? 11u : 8u) : 0;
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
        auto format = i ? RHIResourceFormat::R8G8B8A8Snorm : RHIResourceFormat::E5B9G9R9Ufloat;
        if (i == 7) format = RHIResourceFormat::R8Uint;
        if (i == 8 || i == 9) format = RHIResourceFormat::R16G16B16A16SignedFloat;
        if (i == 10) format = RHIResourceFormat::R16SignedFloat;
        auto texture = mDevice->CreateTexture({
            .resource = {.userData = GPUScene::kTextureAllocationTag},
            .dimension = RHITextureDimension::E3D,
            .usage = RHITextureUsageBits::TransferDestination | RHITextureUsageBits::SampledImage,
            .extent = i == 7 ? MaskExtent(extent) : extent, .format = format});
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
    if (!mProbeAtlasData)
    {
        mProbeVolumes = ConstructUnique<UploadGPUPagedBuffer<GSProbeVolume>>(
            mAllocator, mDevice, mAllocator, mUploadRetirement, 65536u, "Probe Volumes");
        mProbeAtlasData = ConstructUnique<UploadGPUPagedBuffer<uint32_t>>(
            mAllocator, mDevice, mAllocator, mUploadRetirement, 65536u, "Probe atlas data");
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
    mProbeAtlasData->BeginUpdate();
    uint32_t stride = Product(atlas.extent);
    auto stage = [&](uint32_t plane, const void* pixels, size_t bytes)
    {
        // Spatial pages and their pending copies survive a relight before the first draw.
        bool fixed = plane >= 7;
        auto& pages = fixed ? *mProbeSpatial : *mProbeAtlasData;
        auto [data, first] = pages.AllocateMore(uint32_t(bytes / 4), 4);
        std::memcpy(data, pixels, bytes);
        auto src = pages.Resolve(first);
        CHECK(src.offset <= UINT32_MAX);
        auto texture = mTexture3DPool.GetResource(mProbeAtlasImages.slots[plane]);
        auto& uploads = fixed ? mProbeStaticUploads : mProbeAtlasUploads;
        uploads.push_back({texture, src.buffer, mProbeAtlasInitialized,
            {.srcBufferOffset = uint32_t(src.offset), .dstLayer = {.aspect = RHITextureAspectFlagBits::Color},
             .extent = plane == 7 ? MaskExtent(atlas.extent) : atlas.extent}});
    };
    for (uint32_t plane = 0; plane < 7 && stride; ++plane)
        stage(plane, atlas.planes.data() + size_t(plane) * stride, size_t(stride) * 4);
    if (!atlas.masks.empty()) stage(7, atlas.masks.data(), atlas.masks.size());
    if (!atlas.sky.empty())
    {
        stage(8, atlas.sky.data(), size_t(stride) * 8);
        stage(9, atlas.sky.data() + size_t(stride) * 4, size_t(stride) * 8);
        stage(10, atlas.sky.data() + size_t(stride) * 8, size_t(stride) * 2);
    }
    auto [scales, scaleOffset] = mProbeAtlasData->AllocateMore(uint32_t(atlas.scales.size()));
    if (scales) std::memcpy(scales, atlas.scales.data(), atlas.scales.size() * sizeof(uint32_t));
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
                   .visibility = mProbeAtlasImages.slots[7],
                   .validityBits = v.cellVisibility.empty() ? ~0u : upload(v.validity),
                   .skyTextures = {~0u, ~0u, ~0u}};
            if (!v.transfer.empty())
                std::copy_n(mProbeAtlasImages.slots + 8, 3, row.skyTextures);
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
        row.atlasScales = scaleOffset;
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
RHIBuffer* GPUScene::GetProbeAtlasData() const
{
    return mImpl->mProbeAtlasData ? mImpl->mProbeAtlasData->GetPageTable() : nullptr;
}

uint64_t GPUScene::GetBakeSourceKey() const
{
    auto const& s = mLastUpdateResult;
    return FNV1a64(s.instancesHash, s.materialsHash, s.lightsHash, s.emissiveClustersHash, mEnvMapIndex.index,
                   mEnvMapIndex.version, mImpl->mDynamicHistoryRevision);
}
