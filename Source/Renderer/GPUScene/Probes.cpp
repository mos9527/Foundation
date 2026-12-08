#include <cstring>
#include "Details.hpp"

static_assert(sizeof(GSProbeVolume) == 44);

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

void GPUScene::Details::CommitProbes(GPUSceneTables const& tables, UpdateResult& res)
{
    auto const& previous = owner.mLastUpdateResult;
    res.probeHash = tables.probeVolumes.empty() ? 0 : FNV1a64(tables.probeVolumes);
    for (auto h : tables.probeVolumes)
        CHECK_MSG(owner.Query(h) == Result::Ready, "Invalid probe volume handle");
    if (res.probeHash == previous.probeHash && tables.probeVolumes.size() == previous.probeVolumes.count)
    {
        res.probeVolumes = previous.probeVolumes;
        return;
    }
    if (!mProbes)
    {
        mProbeVolumes = ConstructUnique<UploadGPUPagedBuffer<GSProbeVolume>>(
            mAllocator, mDevice, mAllocator, mUploadRetirement, 65536u, "Probe Volumes");
        mProbes = ConstructUnique<UploadGPUPagedBuffer<FProbeSH>>(mAllocator, mDevice, mAllocator, mUploadRetirement,
                                                                  65536u, "Probe SH");
    }
    mProbes->BeginUpdate();
    auto count = uint32_t(tables.probeVolumes.size());
    auto [rows, offset] = mProbeVolumes->Allocate(count);
    res.probeVolumes = {offset, count};
    for (auto h : tables.probeVolumes)
    {
        auto const& v = mProbeSlots[h.index].volume;
        auto const& g = v.grid;
        auto [data, first] = mProbes->AllocateMore(g.Size());
        std::memcpy(data, v.probes.data(), v.probes.size() * sizeof(FProbeSH));
        *rows++ = {g.lower, g.upper, g.counts.x, g.counts.y, g.counts.z, {first, g.Size()}};
    }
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
