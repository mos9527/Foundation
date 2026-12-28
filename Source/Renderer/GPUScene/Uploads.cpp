#include "Details.hpp"
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <limits>

static constexpr size_t kUploadBudgetSlack = 1ull * (1ull << 20);
static constexpr size_t kUploadStagingAlignment = 64ull << 10u;
static constexpr size_t kUploadStagingBuffers = 1u;
static constexpr size_t kBLASBuildBatchSize = 32u;

static size_t GPUSceneTextureSubresourceFootprint(FTextureHeader const& metadata, uint32_t layer, uint32_t mip)
{
    uint32_t const alignment = std::max(metadata.GetBpp() / 8, metadata.GetBlockSize());
    CHECK_MSG(alignment != 0, "Unsupported texture format {}", metadata.GetFormat());
    size_t const size = metadata.GetSubresourceSize(layer, mip);
    CHECK_MSG(size <= std::numeric_limits<size_t>::max() - (alignment - 1u),
              "Texture subresource staging footprint exceeds addressable range");
    return size + alignment - 1u;
}

static void GPUSceneAccumulateUploadBudget(size_t& budget, size_t bytes)
{
    CHECK_MSG(bytes <= std::numeric_limits<size_t>::max() - budget, "GPUScene upload staging budget overflow");
    budget += bytes;
}

static void TransitionTextureLayout(RHICommandList* cmd, RHITexture* texture, FTextureHeader const& metadata,
                                    RHITextureLayout from, RHITextureLayout to)
{
    auto range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color, 0, metadata.GetNumMips(), 0,
                                                    texture->mDesc.arrayLayers);
    cmd->BeginTransition();
    bool const starting = to == RHITextureLayout::TransferDst;
    cmd->SetImageTransition(texture, {
        .srcAccess = starting ? RHIResourceAccess{} : RHIResourceAccess(RHIResourceAccessBits::TransferWrite),
        .dstAccess = starting ? RHIResourceAccess(RHIResourceAccessBits::TransferWrite) : RHIResourceAccess{},
        .srcStage = starting ? RHIPipelineStageBits::TopOfPipe : RHIPipelineStageBits::Transfer,
        .dstStage = starting ? RHIPipelineStageBits::Transfer : RHIPipelineStageBits::BottomOfPipe,
        .srcImgLayout = from, .dstImgLayout = to, .srcImgRange = range});
    cmd->EndTransition();
}

GPUScene::Result GPUScene::Details::Upload(RHIBuffer* dst, Span<const unsigned char> data, uint32_t dstOffset)
{
    if (!dst || data.empty())
        return Result::InvalidInput;
    PendingBufferUpload pending{dst, dstOffset, Vector<unsigned char>(mAllocator)};
    pending.data.assign(data.begin(), data.end());
    EnqueueUpload(mUploadBufferQueue, std::move(pending));
    return Result::InProgress;
}

void GPUScene::Details::EnsureUploadCapacity(size_t stagingBudget)
{
    stagingBudget = std::max<size_t>(stagingBudget, 1u);
    CHECK_MSG(stagingBudget <= UINT32_MAX - (kUploadStagingAlignment - 1u),
              "GPUScene upload staging exceeds uint32 copy offset limit: {} bytes", stagingBudget);
    size_t const requiredCapacity = AlignUp(stagingBudget, kUploadStagingAlignment);

    if (!mImmediateUpload || mImmediateUploadCapacity < requiredCapacity)
    {
        if (mImmediateUpload)
            mImmediateUpload->WaitIdle();
        mImmediateUploadCapacity = requiredCapacity;
        // NOTE: BLAS builds happen on their own cmdlists on Graphics queue.
        mImmediateUpload = ConstructUnique<ImmediateUpload>(mAllocator, mDevice, mImmediateUploadCapacity,
                                                            RHIDeviceQueueType::Transfer, kUploadStagingBuffers,
                                                            kBufferAllocationTag);
    }
}

bool GPUScene::Details::UploadBatchBegin()
{
    CHECK(!mActiveUpload);
    auto state = ConstructUnique<UploadBatchState>(mAllocator, mAllocator);
    // Keep BLAS submits bounded to avoid TDR on large scenes.
    PendingGeometryUpload g;
    while (state->geometry.size() < kBLASBuildBatchSize && mUploadGeometryQueue.Pop(g))
        state->geometry.push_back(std::move(g));
    PendingTextureUpload t;
    while (mUploadTextureQueue.Pop(t))
        state->textures.push_back(std::move(t));
    PendingBufferUpload b;
    while (mUploadBufferQueue.Pop(b))
        state->buffers.push_back(b);

    state->itemCount = state->geometry.size() + state->textures.size() + state->buffers.size();
    if (state->itemCount == 0)
        return false;

    size_t stagingBudget = 0;
    if (!mDirectGeometryUpload)
        for (PendingGeometryUpload const& pending : state->geometry)
            GPUSceneAccumulateUploadBudget(stagingBudget, pending.footprint);
    for (PendingTextureUpload const& pending : state->textures)
    {
        auto const& metadata = static_cast<FTextureHeader const&>(pending.source);
        for (uint32_t layer = 0; layer < metadata.GetNumLayers(); ++layer)
            for (uint32_t mip = 0; mip < metadata.GetNumMips(); ++mip)
                GPUSceneAccumulateUploadBudget(
                    stagingBudget, GPUSceneTextureSubresourceFootprint(metadata, layer, mip));
    }
    for (PendingBufferUpload const& pending : state->buffers)
        GPUSceneAccumulateUploadBudget(stagingBudget, pending.data.size());
    EnsureUploadCapacity(stagingBudget);
    size_t taskCount = 0;
    for (PendingGeometryUpload const& pending : state->geometry)
    {
        if (pending.mesh)
            taskCount += 5u + (!pending.mesh->lods.empty() ? 1u : 0u);
        else
            taskCount += 3u;
    }
    for (PendingTextureUpload const& pending : state->textures)
    {
        auto const& metadata = static_cast<FTextureHeader const&>(pending.source);
        taskCount += static_cast<size_t>(metadata.GetNumLayers()) * metadata.GetNumMips();
    }

    UploadBatchState* batchState = state.get();
    state->prepareJob = mJobs->CreateJob("GPUScenePrepare", [this, batchState] { PrepareUploads(*batchState); });
    size_t const chunkCount = std::min(taskCount, std::max<size_t>(mJobs->GetMaxConcurrency() * 4u, 1u));
    Vector<JobHandle> decodeJobs(mAllocator);
    decodeJobs.reserve(chunkCount);
    for (size_t chunk = 0; chunk < chunkCount; ++chunk)
    {
        decodeJobs.push_back(mJobs->CreateJobAfter("GPUSceneDecode", Span<const JobHandle>(&state->prepareJob, 1),
                                                   [this, batchState, chunk, chunkCount](JobContext& context)
                                                   {
                                                       size_t const count = batchState->writes.size();
                                                       size_t const begin = count * chunk / chunkCount;
                                                       size_t const end = count * (chunk + 1u) / chunkCount;
                                                       DecodeUploads(*batchState, begin, end, context);
                                                   }));
    }
    state->decodeJob = decodeJobs.empty()
        ? mJobs->CreateJobAfter("GPUSceneDecode", Span<const JobHandle>(&state->prepareJob, 1), [] {})
        : mJobs->CreateJobAfter("GPUSceneDecode", decodeJobs, [] {});
    // NOTE: Submitting is not waited on by host, see @ref UploadBatchMoveNext
    state->submitJob = mJobs->CreateJobAfter("GPUSceneSubmit", Span<const JobHandle>(&state->decodeJob, 1),
                                             [this, batchState]
                                             {
                                                 LOG(GPUScene, LogDebug, "GPUScene Submitting Uploads")
                                                 SubmitUploads(*batchState);
                                             });
    mActiveUpload = std::move(state);
    return true;
}
// Since we're syncing with GPU semaphores now, Jobs aren't a nice fit.
// Upload queue is synced by a timeline for the driver to do the wait for us.
// What you see here is a small state machines that handles this...
bool GPUScene::Details::UploadBatchMoveNext(size_t timeout)
{
    if (!mActiveUpload)
        return false;
    // [@JobSystem, Submitted] -> A
    if (UploadBatchState& state = *mActiveUpload; state.submitJob.IsDone())
    {
        CHECK(state.submitted.load(std::memory_order_acquire) != 0u);
        state.gpuComplete = !state.nextSemaphoreTimeline || state.nextSemaphoreTimelineValue == 0;
        /* A -> [@GPU, (Upload -> BLAS build completes, BLAS compact completes)] -> B,C */
        // Wait before we move to the next state.
        if (!state.gpuComplete)
        {
            RHIDeviceQueue::TimelinePair wait{state.nextSemaphoreTimeline, state.nextSemaphoreTimelineValue};
            state.gpuComplete =
                mDevice->WaitForTimelineSemaphores(Span<const RHIDeviceQueue::TimelinePair>(&wait, 1), timeout);
        }
        /* B -> [@GPU BLAS compaction] -> A */
        if (state.gpuComplete && state.needsCompaction)
        {
            SubmitBLASCompaction(state);
            state.gpuComplete = false;
            return false;
        }
        /* C -> [@Calling thread, commits uploads!] */
        if (state.gpuComplete)
        {
            UploadBatchEnd(state);
            return true;
        }
    }
    return false;
}

void GPUScene::Retire(Vector<GeometryHandle> geometry, Vector<TextureHandle> textures)
{
    if (geometry.empty() && textures.empty())
        return;
    auto& impl = *mImpl;
    std::lock_guard<Mutex> lock(impl.mUploadStateMutex);
    impl.mUploadRetirement.BeginEpoch();
    impl.mRetiredResources.push_back({impl.mUploadRetirement.Checkpoint(), std::move(geometry), std::move(textures)});
}

GPUScene::Result GPUScene::Details::Poll(size_t timeout)
{
    std::lock_guard<Mutex> drive(mUploadDriveMutex);
    if (mActiveUpload && !mActiveUpload->lodChanges.empty())
    {
        if (!UploadBatchMoveNext(timeout))
            return Result::InProgress;
        mActiveUpload.reset();
    }
    if (mUploadPending.load(std::memory_order_acquire) == 0)
    {
        if (mActiveUpload)
            mActiveUpload.reset();
        std::lock_guard<Mutex> lock(mUploadStateMutex);
        // Finish or discard a whole generation before recycling any of its geometry handles.
        if (PollLOD() == Result::InProgress)
            return Result::InProgress;
        if (!mRetiredResources.empty())
        {
            std::erase_if(mRetiredResources, [&](RetiredResources const& batch)
            {
                if (!mUploadRetirement.IsComplete(batch.checkpoint))
                    return false;
                for (auto h : batch.geometry)
                    if (h.IsValid() && h.index < mGeometry.size() && mGeometry[h.index].live &&
                        mGeometry[h.index].version == h.version)
                        FreeGeometry(h.index);
                for (auto h : batch.textures)
                {
                    auto& slots = TextureSlots(h.pool);
                    if (h.IsValid() && h.index < slots.size() && slots[h.index].live && slots[h.index].version == h.version)
                        FreeTextureSlot(h.pool, h.index);
                }
                return true;
            });
        }
        return Result::Ready;
    }
    if (mActiveUpload && UploadBatchMoveNext(timeout))
        mActiveUpload.reset();
    if (!mActiveUpload)
        UploadBatchBegin();
    return Result::InProgress;
}

void GPUScene::Details::Join()
{
    while (Poll(0u) == Result::InProgress)
        std::this_thread::yield();
}

void GPUScene::Details::PrepareUploads(UploadBatchState& state)
{
    CHECK_MSG(mImmediateUpload->TryBeginBatch(state.batch), "No reusable GPUScene upload lane");
    size_t maxBlob = 0;
    auto IncludeBlob = [&](FBlobRef const& blob)
    {
        if (blob.codec != FBlobCodec::None)
            maxBlob = std::max(maxBlob, static_cast<size_t>(blob.decodedSize));
    };
    for (PendingGeometryUpload const& pending : state.geometry)
    {
        if (pending.mesh)
        {
            IncludeBlob(pending.mesh->vertices);
            IncludeBlob(pending.mesh->uv1);
            if (!pending.mesh->lods.empty())
                IncludeBlob(pending.mesh->lods[0].indices);
            IncludeBlob(pending.mesh->dagGroups);
            IncludeBlob(pending.mesh->dagMeshlets);
            IncludeBlob(pending.mesh->dagMeshletVtx);
            IncludeBlob(pending.mesh->dagMeshletTri);
            IncludeBlob(pending.mesh->emissiveMeshlets);
            IncludeBlob(pending.mesh->emissiveAliases);
            IncludeBlob(pending.mesh->emissivePrimitiveMap);
        }
        else
        {
            IncludeBlob(pending.curve->vertices);
            IncludeBlob(pending.curve->indices);
            IncludeBlob(pending.curve->leaves);
        }
    }
    for (PendingTextureUpload const& pending : state.textures)
    {
        FTextureHeader const& metadata = static_cast<FTextureHeader const&>(pending.source);
        for (uint32_t layer = 0; layer < metadata.GetNumLayers(); ++layer)
            for (uint32_t mip = 0; mip < metadata.GetNumMips(); ++mip)
                IncludeBlob(pending.source.GetSubresourceBlob(layer, mip));
    }

    size_t const workerCount = mJobs->GetMaxConcurrency();
    size_t const laneBudget = std::max<size_t>(maxBlob + kUploadBudgetSlack, alignof(std::max_align_t));
    state.scratchArena = mAllocator->AllocateArena(laneBudget * workerCount);
    CHECK(state.scratchArena.memory != nullptr);
    state.scratchArenas.resize(workerCount);
    state.scratchAllocators.reserve(workerCount);
    char* scratch = static_cast<char*>(state.scratchArena.memory);
    for (size_t i = 0; i < workerCount; ++i)
    {
        state.scratchArenas[i] = {scratch + i * laneBudget, laneBudget};
        state.scratchAllocators.push_back(ConstructUnique<AllocatorStack>(mAllocator, state.scratchArenas[i]));
    }

    Vector<size_t> order(state.geometry.size(), mAllocator);
    for (size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::sort(order.begin(), order.end(),
              [&](size_t a, size_t b) { return state.geometry[a].footprint > state.geometry[b].footprint; });
    for (size_t index : order)
    {
        PendingGeometryUpload& pending = state.geometry[index];
        auto lod = ReadLODSource(pending);
        std::lock_guard<Mutex> lock(mUploadStateMutex);
        Geometry* geometry = ResolveGeometry(pending.handle);
        CHECK_MSG(geometry, "Pending geometry references a freed slot");
        geometry->lodSource = std::move(lod);
        size_t const firstWrite = state.writes.size();
        size_t const staged = pending.mesh
            ? StageMesh(&state.batch, *pending.mesh, geometry->mesh, geometry->offset, state.writes)
            : StageCurve(&state.batch, *pending.curve, geometry->curve, geometry->offset, state.writes);
        CHECK_MSG(staged != 0, "Staging buffer too small for geometry upload");
        for (size_t i = firstWrite; i < state.writes.size(); ++i)
            state.writes[i].blobs = &pending.blobs;
        if (pending.buildBLAS)
            state.blasHandles.push_back(pending.handle);
    }
    for (PendingBufferUpload const& pending : state.buffers)
    {
        char* dst = state.batch.Upload(pending.dst, pending.data.size(), pending.dstOffset);
        CHECK_MSG(dst != nullptr, "Staging buffer too small for buffer upload");
        std::memcpy(dst, pending.data.data(), pending.data.size());
    }
    struct Subresource
    {
        size_t slot;
        uint32_t layer;
        uint32_t mip;
        size_t footprint;
    };
    Vector<Subresource> subresources(mAllocator);
    for (size_t slot = 0; slot < state.textures.size(); ++slot)
    {
        FTextureHeader const& metadata = static_cast<FTextureHeader const&>(state.textures[slot].source);
        for (uint32_t layer = 0; layer < metadata.GetNumLayers(); ++layer)
            for (uint32_t mip = 0; mip < metadata.GetNumMips(); ++mip)
                subresources.push_back({slot, layer, mip, GPUSceneTextureSubresourceFootprint(metadata, layer, mip)});
    }
    std::sort(subresources.begin(), subresources.end(),
              [](Subresource const& a, Subresource const& b) { return a.footprint > b.footprint; });
    Vector<uint8_t> transitioned(state.textures.size(), 0u, mAllocator);
    for (Subresource const& subresource : subresources)
    {
        PendingTextureUpload& pending = state.textures[subresource.slot];
        FTextureHeader const& metadata = static_cast<FTextureHeader const&>(pending.source);
        RHITexture* texture = SelectTexturePool(metadata.GetViewDimension()).GetResource(pending.index);
        CHECK(texture != nullptr);
        if (!transitioned[subresource.slot])
        {
            TransitionTextureLayout(state.batch.Get(), texture, metadata, RHITextureLayout::Undefined,
                                    RHITextureLayout::TransferDst);
            transitioned[subresource.slot] = 1u;
        }
        size_t const firstWrite = state.writes.size();
        size_t const staged = StageTextureSubresource(&state.batch, pending.source, texture, subresource.layer,
                                                      subresource.mip, state.writes);
        CHECK_MSG(staged != 0, "Staging buffer too small for texture subresource");
        for (size_t i = firstWrite; i < state.writes.size(); ++i)
            state.writes[i].blobs = &pending.blobs;
    }
    for (size_t slot = 0; slot < state.textures.size(); ++slot)
    {
        if (!transitioned[slot])
            continue;
        PendingTextureUpload& pending = state.textures[slot];
        FTextureHeader const& metadata = static_cast<FTextureHeader const&>(pending.source);
        RHITexture* texture = SelectTexturePool(metadata.GetViewDimension()).GetResource(pending.index);
        TransitionTextureLayout(state.batch.Get(), texture, metadata, RHITextureLayout::TransferDst,
                                RHITextureLayout::ShaderReadOnly);
        state.uploadedTextures.emplace_back(pending.index, ClassifyTexturePool(metadata.GetViewDimension()));
    }
}

void GPUScene::Details::DecodeUploads(UploadBatchState& state, size_t begin, size_t end, JobContext& context)
{
    AllocatorStack& scratch = *state.scratchAllocators[context.GetWorkerId()];
    for (size_t i = begin; i < end; ++i)
    {
        BlobCopyTask const& write = state.writes[i];
        CHECK(write.blobs != nullptr);
        if (write.blob.codec != FBlobCodec::None)
        {
            scratch.Reset(state.scratchArenas[context.GetWorkerId()]);
            write.blobs->ReadBytes(write.blob, write.dst, write.size, &scratch);
        }
        else
            write.blobs->ReadBytes(write.blob, write.dst, write.size, nullptr);
    }
}

void GPUScene::Details::SubmitUploads(UploadBatchState& state)
{
    // Decode jobs have completed; non-coherent direct mappings must be flushed now,
    // before the submission that makes these geometry pages visible to BLAS builds.
    FlushDirectGeometryUpload();
    state.batch.End();
    state.nextSemaphoreTimeline = mImmediateUpload->CompletionTimeline();
    state.nextSemaphoreTimelineValue = state.batch.CompletionValue();
    if (!state.blasHandles.empty())
    {
        RHIDeviceQueue::TimelinePair wait{state.nextSemaphoreTimeline, state.nextSemaphoreTimelineValue};
        RHIPipelineStage waitStage = RHIPipelineStageBits::AccelerationBuild;
        SubmitBLAS(state, {.timelineWaits = {&wait, 1}, .waitStages = {&waitStage, 1}});
    }
    state.submitted.store(true, std::memory_order_release);
}

void GPUScene::Details::UploadBatchEnd(UploadBatchState& state)
{
    std::lock_guard<Mutex> lock(mUploadStateMutex);
    if (!state.lodChanges.empty())
    {
        if (state.lodResult != Result::Ready)
        {
            if (!mLODRestart)
                mLODResult = state.lodResult;
            mLODRestart = true;
            return;
        }
        CHECK(state.lodChanges.size() == state.geometryBLAS.size());
        for (size_t i = 0; i < state.lodChanges.size(); ++i)
            state.lodChanges[i].blas = state.geometryBLAS[i];
        return;
    }
    CHECK(state.blasHandles.size() == state.geometryBLAS.size());
    for (size_t i = 0; i < state.blasHandles.size(); ++i)
    {
        if (Geometry* geometry = ResolveGeometry(state.blasHandles[i]))
        {
            mTLASDirty = true;
            geometry->blas = state.geometryBLAS[i];
            if (geometry->lodSource && mLODRequested > 0)
                RequestLODRebuild();
        }
    }
    // Raster-only meshes finish with the same transfer fence, without a BLAS slot.
    for (auto const& pending : state.geometry)
        if (Geometry* geometry = ResolveGeometry(pending.handle))
            geometry->state = ResourceState::Ready;
    for (auto const& [index, poolKind] : state.uploadedTextures)
    {
        Vector<Texture>& slots = TextureSlots(poolKind);
        if (index < slots.size())
            slots[index].resident = true;
    }
    mUploadPending.fetch_sub(state.itemCount, std::memory_order_release);
}
