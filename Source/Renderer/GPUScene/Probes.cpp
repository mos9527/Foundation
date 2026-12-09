#include <Core/JobSystem.hpp>
#include <cstring>
#include <glm/gtc/packing.hpp>
#include "Details.hpp"

static_assert(sizeof(GSProbeVolume) == 152);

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

bool GPUScene::Details::PrepareProbes(GPUSceneTables const& tables, UpdateResult& res, Vector<FProbeSH>& resolved)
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
    if (dynamic)
    {
        auto lighting = PrepareLighting(tables.lights, owner.mEnvSHCoeffs, owner.HasEnvironmentMap());
        for (auto h : tables.probeVolumes)
        {
            auto& v = mProbeSlots[h.index].volume;
            if (v.transfer.empty())
                continue;
            auto first = resolved.size();
            resolved.resize(first + v.probes.size());
            res.probeSunUnavailable |= !Resolve(v, lighting, resolved.data() + first, mJobs, &res.probeSunOutOfRange);
        }
    }
    return true;
}

void GPUScene::Details::CommitProbes(GPUSceneTables const& tables, UpdateResult& res, Span<const FProbeSH> resolved)
{
    uint64_t layout = tables.probeVolumes.empty() ? 0 : FNV1a64(tables.probeVolumes);
    if (!mProbes)
    {
        mProbeVolumes = ConstructUnique<UploadGPUPagedBuffer<GSProbeVolume>>(
            mAllocator, mDevice, mAllocator, mUploadRetirement, 65536u, "Probe Volumes");
        mProbes = ConstructUnique<UploadGPUPagedBuffer<FProbeSH>>(mAllocator, mDevice, mAllocator, mUploadRetirement,
                                                                  65536u, "Probe SH");
        mProbeSpatial = ConstructUnique<UploadGPUPagedBuffer<uint32_t>>(mAllocator, mDevice, mAllocator,
                                                                        mUploadRetirement, 65536u, "Probe visibility");
    }
    uint32_t count = uint32_t(tables.probeVolumes.size());
    bool rebuild = layout != mProbeLayoutHash || count != mProbeRows.size();
    if (rebuild)
    {
        mProbeSpatial->BeginUpdate();
        mProbeRows.resize(count);
        mProbeLayoutHash = layout;
    }
    mProbes->BeginUpdate();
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
            row = {g.axes * g.lower, g.upper - g.lower, g.counts.x, g.counts.y, g.counts.z, {}, upload(v.children),
                   0.f, upload(v.cells), upload(v.bricks), upload(v.visibility), ~0u};
            const mat3 dual = transpose(inverse(g.axes));
            for (int a = 0; a < 3; ++a)
            {
                row.axes[a] = g.axes[a];
                row.dual[a] = float4(dual[a], 1.f / length(dual[a]));
            }
            // Sky visibility never changes when relighting. Keep the much larger bounce matrix on the CPU.
            if (!v.transfer.empty())
            {
                auto [sky, first] = mProbeSpatial->AllocateMore(uint32_t(v.transfer.size()) * 5);
                row.skyVisibility = first;
                for (auto const& t : v.transfer)
                {
                    sky[4] = 0;
                    std::memcpy(sky, t.sky, sizeof(t.sky));
                    sky += 5;
                }
            }
        }
        uint32_t n = uint32_t(v.probes.size());
        auto [data, first] = mProbes->AllocateMore(n);
        if (v.transfer.empty())
            std::memcpy(data, v.probes.data(), n * sizeof(FProbeSH));
        else
        {
            std::memcpy(data, resolved.data(), n * sizeof(FProbeSH));
            resolved = resolved.subspan(n);
        }
        row.blendDistance = tables.probeBlendDistances.empty() ? 0.f : tables.probeBlendDistances[i];
        row.probes = {first, n};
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
RHIBuffer* GPUScene::GetProbeBuffer() const { return mImpl->mProbes ? mImpl->mProbes->GetPageTable() : nullptr; }

uint64_t GPUScene::GetBakeSourceKey() const
{
    auto const& s = mLastUpdateResult;
    return FNV1a64(s.instancesHash, s.materialsHash, s.lightsHash, s.emissiveClustersHash, mEnvMapIndex.index,
                   mEnvMapIndex.version, mImpl->mDynamicHistoryRevision);
}
