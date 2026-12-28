#include "Details.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

GPUScene::Result GPUScene::SetStaticMeshLOD(float error)
{
    if (mBakeSource || !std::isfinite(error) || error < 0 || error == std::numeric_limits<float>::max())
        return Result::InvalidInput;
    auto& s = *mImpl;
    std::lock_guard<Mutex> lock(s.mUploadStateMutex);
    if (s.mBakeViews && error != 0)
        return Result::InvalidInput;
    if (s.mLODRequested != error || (s.mLODResult != Result::Ready && s.mLODResult != Result::InProgress))
    {
        s.mLODRequested = error;
        s.RequestLODRebuild();
    }
    return s.mLODResult;
}

GPUScene::Result GPUScene::QueryStaticMeshLOD(float& outError) const
{
    auto& s = *Assets().mImpl;
    std::lock_guard<Mutex> lock(s.mUploadStateMutex);
    outError = s.mLODActive;
    return s.mLODResult;
}

uint64_t GPUScene::StaticMeshLODRevision() const
{
    auto& s = *Assets().mImpl;
    std::lock_guard<Mutex> lock(s.mUploadStateMutex);
    return s.mLODRevision;
}

void GPUScene::Details::RequestLODRebuild()
{
    // Never mutate the pending spans while the worker or the GPU may still be consuming a batch.
    mLODRestart = true;
    mLODResult = Result::InProgress;
}

SharedPtr<const GPUScene::Details::LODSource> GPUScene::Details::ReadLODSource(PendingGeometryUpload const& pending)
{
    if (!pending.buildBLAS || !pending.mesh || !pending.mesh->dagGroups.count)
        return {};
    auto const& mesh = *pending.mesh;
    auto const& blobs = pending.blobs;
    auto source = ConstructShared<LODSource>(GLOBAL_ALLOC);
    CHECK(blobs.ReadArray(mesh.dagGroups, source->groups, GLOBAL_ALLOC));
    for (auto const& group : source->groups)
        if (group.error < std::numeric_limits<float>::max())
            source->thresholds.push_back(group.error);
    if (source->thresholds.empty())
        return {};
    std::sort(source->thresholds.begin(), source->thresholds.end());
    CHECK(blobs.ReadArray(mesh.dagMeshlets, source->meshlets, GLOBAL_ALLOC));
    CHECK(blobs.ReadArray(mesh.dagMeshletVtx, source->vertices, GLOBAL_ALLOC));
    CHECK(blobs.ReadArray(mesh.dagMeshletTri, source->triangles, GLOBAL_ALLOC));
    // Position is the only attribute needed to reconstruct the area sampling distribution.
    auto vertices = blobs.ReadArray<FQVertex>(mesh.vertices);
    source->positions.resize(vertices.size());
    for (size_t i = 0; i < vertices.size(); ++i)
        std::memcpy(source->positions[i].xyz, vertices[i].position, sizeof(LODSource::Position));
    return source;
}

void GPUScene::Details::ReleaseCut(uint32_t blas, uint32_t offset)
{
    if (blas != UINT32_MAX)
    {
        mBLASes[blas].Reset();
        mBLASBuffers[blas].reset();
        mBLASFreelist.push_back(blas);
    }
    if (offset != UINT32_MAX)
        mPrimitive->Free(offset);
}

void GPUScene::Details::PublishCuts()
{
    mUploadRetirement.BeginEpoch();
    const size_t checkpoint = mUploadRetirement.Checkpoint();
    for (auto& change : mLODPending)
    {
        auto* g = ResolveGeometry(change.handle);
        CHECK(g && change.blas != UINT32_MAX);
        mRetiredCuts.push_back({checkpoint, g->blas, g->cut ? g->cut->offset : UINT32_MAX});
        g->blas = change.blas;
        g->cut = std::move(change.cut);
    }
    // Each header shares the original vertex frame, DAG and raster data. Only the IB and emitter tables differ.
    if (!owner.mCommittedInstances.empty())
    {
        for (auto& inst : owner.mCommittedInstances)
        {
            inst.resourceOffset = mGeometry[inst.resourceIndex].ActiveOffset();
            inst.emissiveClusterOffset = UINT32_MAX;
        }
        auto result = owner.mLastUpdateResult;
        UpdateRayTables({.instances = owner.mCommittedInstances, .materials = owner.mCommittedMaterials,
                         .lights = owner.mCommittedLights}, result);
        owner.mLastUpdateResult = result;
    }
    mTLASDirty = true;
    ++mLODRevision;
}

GPUScene::Result GPUScene::Details::PollLOD()
{
    // Called by Poll under the upload drive and residency locks, between submissions.
    std::erase_if(mRetiredCuts, [&](RetiredCut const& cut) {
        if (!mUploadRetirement.IsComplete(cut.checkpoint)) return false;
        ReleaseCut(cut.blas, cut.offset);
        return true;
    });
    if (mLODRestart)
    {
        for (auto& change : mLODPending)
            ReleaseCut(change.blas, change.cut ? change.cut->offset : UINT32_MAX);
        mLODPending.clear();
        mLODRestart = false;
        mLODNext = 0;
        if (mLODResult != Result::InProgress)
            return mLODResult;
        for (uint32_t i = 0; i < mGeometry.size(); ++i)
        {
            auto const& g = mGeometry[i];
            if (!g.live || !g.lodSource || g.state != ResourceState::Ready)
                continue;
            auto const& errors = g.lodSource->thresholds;
            uint32_t const level = mLODRequested == 0 ? 0u :
                uint32_t(std::upper_bound(errors.begin(), errors.end(), mLODRequested) - errors.begin());
            if (level != (g.cut ? g.cut->level : 0u))
                mLODPending.push_back({{i, g.version}, level});
        }
    }
    if (mLODResult != Result::InProgress)
        return mLODResult;
    if (mLODNext < mLODPending.size())
    {
        auto state = ConstructUnique<UploadBatchState>(mAllocator, mAllocator);
        size_t count = std::min<size_t>(32, mLODPending.size() - mLODNext);
        state->lodChanges = {mLODPending.data() + mLODNext, count};
        mLODNext += count;
        state->submitJob = mJobs->CreateJob("Static mesh LOD", [this, batch = state.get(), error = mLODRequested] {
            BuildLODBatch(*batch, error);
            batch->submitted.store(true, std::memory_order_release);
        });
        mActiveUpload = std::move(state);
        return Result::InProgress;
    }
    if (!mLODPending.empty())
    {
        PublishCuts();
        mLODPending.clear();
    }
    mLODActive = mLODRequested;
    mLODResult = Result::Ready;
    return mLODResult;
}

void GPUScene::Details::BuildLODBatch(UploadBatchState& state, float error)
{
    size_t stagingBytes = 0;
    for (auto& change : state.lodChanges)
    {
        state.blasHandles.push_back(change.handle);
        if (!change.level)
            continue; // Rebuild against the immutable LOD0 header and original triangle order.

        SharedPtr<const LODSource> source;
        change.cut = ConstructUnique<MeshCut>(mAllocator);
        auto& cut = *change.cut;
        cut.level = change.level;
        {
            std::lock_guard<Mutex> lock(mUploadStateMutex);
            auto* g = ResolveGeometry(change.handle);
            CHECK(g);
            source = g->lodSource;
            cut.header = g->mesh;
        }
        auto const& dag = *source;
        auto& mesh = cut.header;
        Vector<uint32_t> indices(mAllocator), primitiveMap(mAllocator);
        Vector<GSAlias> aliases(mAllocator);
        auto position = [&](uint32_t index) {
            auto const* q = dag.positions[index].xyz;
            return float3(q[0], q[1], q[2]) / 32767.f * mesh.frame.Extent();
        };
        for (uint32_t id = 0; id < dag.meshlets.size(); ++id)
        {
            auto const& m = dag.meshlets[id];
            // Same half-open error interval as ECSCullMeshlets, in object space, without visibility tests.
            if (dag.groups[m.group].error <= error ||
                (m.refined != UINT32_MAX && dag.groups[m.refined].error > error))
                continue;
            if (cut.emitters.size() >= (1u << 24u))
            {
                state.lodResult = Result::InvalidInput;
                return;
            }
            float areas[kMeshletMaxTriangles];
            float area = 0;
            auto const ordinal = uint32_t(cut.emitters.size());
            for (uint32_t t = 0; t < m.triCount; ++t)
            {
                float3 p[3];
                for (uint32_t j = 0; j < 3; ++j)
                {
                    auto vertex = dag.vertices[m.vtxOffset + dag.triangles[m.triOffset + 3 * t + j]];
                    indices.push_back(vertex);
                    p[j] = position(vertex);
                }
                areas[t] = .5f * length(cross(p[1] - p[0], p[2] - p[0]));
                area += areas[t];
                primitiveMap.push_back((ordinal << 8u) | t);
            }
            cut.emitters.push_back({id, uint32_t(aliases.size()), m.triCount, area,
                                    float3(m.centerRadius), m.centerRadius.w});
            AliasTable alias({areas, m.triCount}, mAllocator);
            aliases.insert(aliases.end(), alias.mBins.begin(), alias.mBins.end());
        }
        if (indices.empty())
        {
            state.lodResult = Result::InvalidInput;
            return;
        }
        size_t const bytes = sizeof(GSMesh) + indices.size() * sizeof(uint32_t) +
            cut.emitters.size() * sizeof(FEmissiveMeshlet) + aliases.size() * sizeof(GSAlias) +
            primitiveMap.size() * sizeof(uint32_t);
        RHIBuffer* buffer;
        uint32_t offset;
        {
            std::lock_guard<Mutex> lock(mUploadStateMutex);
            cut.offset = mPrimitive->Allocate(bytes, 16);
            if (cut.offset == UINT32_MAX)
            {
                state.lodResult = Result::OutOfMemory;
                return;
            }
            auto dst = mPrimitive->Resolve(cut.offset, bytes);
            buffer = dst.buffer;
            offset = uint32_t(dst.offset);
        }
        char* data;
        if (mDirectGeometryUpload)
            data = buffer->Map<char>() + offset;
        else
        {
            auto& pending = state.buffers.emplace_back();
            pending.dst = buffer;
            pending.dstOffset = offset;
            pending.data.resize(bytes);
            data = reinterpret_cast<char*>(pending.data.data());
            stagingBytes += bytes;
        }
        uint32_t cursor = sizeof(GSMesh);
        auto append = [&](auto const& values) {
            GSOffsetCount range{cut.offset + cursor, uint32_t(values.size())};
            size_t size = values.size() * sizeof(values[0]);
            std::memcpy(data + cursor, values.data(), size);
            cursor += uint32_t(size);
            return range;
        };
        mesh.indices = append(indices);
        mesh.emissiveMeshlets = append(cut.emitters);
        mesh.emissiveAliases = append(aliases);
        mesh.emissivePrimitiveMap = append(primitiveMap);
        CHECK(cursor == bytes);
        std::memcpy(data, &mesh, sizeof(mesh));
    }

    if (state.buffers.empty())
    {
        FlushDirectGeometryUpload();
        SubmitBLAS(state, {});
        return;
    }
    EnsureUploadCapacity(stagingBytes);
    CHECK(mImmediateUpload->TryBeginBatch(state.batch));
    for (auto const& pending : state.buffers)
    {
        char* dst = state.batch.Upload(pending.dst, pending.data.size(), pending.dstOffset);
        CHECK(dst);
        std::memcpy(dst, pending.data.data(), pending.data.size());
    }
    SubmitUploads(state);
}
