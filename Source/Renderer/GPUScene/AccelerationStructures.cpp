#include "Details.hpp"
#include <algorithm>
#include <cstring>

static constexpr uint32_t kGPUSceneDynamicRebuildRate = 60u; // frames

static bool IsIntersectableLight(GSLight const& light)
{
    uint32_t type = light.flags & kGSLightTypeMask;
    return type == kGSLightTypeDisk || type == kGSLightTypeRect ||
        ((type == kGSLightTypePoint || type == kGSLightTypeSpot) && light.params.x > 0.0f);
}

static bool IsSunDiskLight(GSLight const& light)
{
    return GSLightTypeCPU(light) == kGSLightTypeDirectional && light.params.x > 0.0f;
}

void GPUScene::Details::SubmitBLAS(UploadBatchState& state, ImmediateSubmitDesc const& submitDesc)
{
    size_t const count = state.blasHandles.size();
    Vector<RHIAccelerationStructureGeometryInfo> geometries(count, mAllocator);
    Vector<RHIAccelerationStructureBuildRangeInfo> ranges(count, mAllocator);
    Vector<RHIAccelerationStructureBuildDesc> builds(count, mAllocator);
    Vector<RHIAccelerationStructureSizeInfo> sizes(count, mAllocator);
    Vector<uint32_t> resultOffsets(count, mAllocator);
    Vector<uint32_t> scratchOffsets(count, mAllocator);
    Vector<uint8_t> curves(count, 0u, mAllocator);
    StackArena<4096> sizeArena;
    AllocatorStack sizeScratch(sizeArena);
    uint32_t meshBytes = 0;
    uint32_t curveBytes = 0;
    uint32_t scratchBytes = 0;
    LOG(GPUScene, LogDebug, "GPUScene constructing {} BLASes", count);
    for (size_t i = 0; i < count; ++i)
    {
        std::lock_guard<Mutex> lock(mUploadStateMutex);
        Geometry* geometry = ResolveGeometry(state.blasHandles[i]);
        CHECK(geometry != nullptr);
        bool const curve = geometry->type == kGSInstanceTypeCurve;
        curves[i] = curve;
        RHIAccelerationStructureGeometryInfo& info = geometries[i];
        info.type = RHIAccelerationGeometryType::Triangles;
        if (curve)
        {
            GSCurveSet const& source = geometry->curve;
            auto vertices = mPrimitive->Resolve(source.vertices.offset, uint64_t(source.vertices.count) * sizeof(FCurveDOTSVertex));
            auto indices = mPrimitive->Resolve(source.indices.offset, uint64_t(source.indices.count) * sizeof(uint32_t));
            info.triangleData = {
                .vertexFormat = RHIResourceFormat::R16G16B16A16SignedFloat,
                .vertexBuffer = vertices.buffer,
                .vertexOffset = static_cast<uint32_t>(vertices.offset),
                .vertexCount = source.vertices.count,
                .vertexStride = sizeof(FCurveDOTSVertex),
                .indexFormat = RHIResourceFormat::R32Uint,
                .indexBuffer = indices.buffer,
                .indexOffset = static_cast<uint32_t>(indices.offset),
                .indexCount = source.indices.count,
            };
            ranges[i] = {.primitiveCount = source.indices.count / 3};
        }
        else
        {
            GSMesh const& source = geometry->mesh;
            auto vertices = mPrimitive->Resolve(source.vertices.offset, uint64_t(source.vertices.count) * sizeof(FQVertex));
            auto indices = mPrimitive->Resolve(source.indices.offset, uint64_t(source.indices.count) * sizeof(uint32_t));
            info.triangleData = {
                .vertexFormat = RHIResourceFormat::R16G16B16A16SignedFloat,
                .vertexBuffer = vertices.buffer,
                .vertexOffset = static_cast<uint32_t>(vertices.offset),
                .vertexCount = source.vertices.count,
                .vertexStride = sizeof(FQVertex),
                .indexFormat = RHIResourceFormat::R32Uint,
                .indexBuffer = indices.buffer,
                .indexOffset = static_cast<uint32_t>(indices.offset),
                .indexCount = source.indices.count,
            };
            ranges[i] = {.primitiveCount = source.indices.count / 3};
        }
        RHIAccelerationStructureBuildFlags const flags = curve
            ? RHIAccelerationStructureBuildFlagsBits::PreferFastTrace
            : RHIAccelerationStructureBuildFlagsBits::PreferFastTrace |
                RHIAccelerationStructureBuildFlagsBits::AllowUpdate |
                RHIAccelerationStructureBuildFlagsBits::AllowCompaction;
        builds[i] = {
            .type = RHIAccelerationStructureType::BottomLevel,
            .flags = flags,
            .operation = RHIAccelerationStructureBuildOp::Build,
            .geometries = {&geometries[i], 1},
            .ranges = {&ranges[i], 1},
        };
        sizeScratch.Reset(sizeArena);
        sizes[i] = mDevice->GetAccelerationStructureSizeInfo(builds[i], sizeScratch.Ptr());
        uint32_t& bytes = curve ? curveBytes : meshBytes;
        resultOffsets[i] = bytes = AlignUp(bytes, 256u);
        bytes += sizes[i].accelerationStructureSize;
        scratchOffsets[i] = scratchBytes = AlignUp(scratchBytes, 256u);
        scratchBytes += sizes[i].buildScratchSize;
    }

    RHIDeviceScopedHandle<RHIBuffer> meshBuffer;
    RHIDeviceScopedHandle<RHIBuffer> curveBuffer;
    auto CreateBLASBuffer = [&](uint32_t bytes)
    {
        return mDevice->CreateBuffer({
            .resource = {.userData = kRTASAllocationTag},
            .usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::DeviceAddress |
                RHIBufferUsageBits::AccelerationStructureStorage,
            .size = bytes,
        });
    };
    if (meshBytes)
        meshBuffer = CreateBLASBuffer(meshBytes);
    if (curveBytes)
        curveBuffer = CreateBLASBuffer(curveBytes);
    state.blasScratch = mDevice->CreateBuffer({
        .resource = {.userData = kRTASAllocationTag},
        .usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::DeviceAddress,
        .size = scratchBytes,
        .alignment = 256,
    });
    state.blasContext = ConstructUnique<ImmediateContext>(mAllocator, RHIDeviceQueueType::Compute, mDevice);
    RHICommandList* cmd = state.blasContext->Get();
    cmd->Begin();
    state.geometryBLAS.resize(count, UINT32_MAX);

    {
        std::lock_guard<Mutex> lock(mUploadStateMutex);
        if (meshBuffer)
            state.uncompactedBLASBuffer = std::move(meshBuffer);
        if (curveBuffer)
            mCurveBLASBuffers.push_back(std::move(curveBuffer));
        RHIBuffer* meshStorage = meshBytes ? state.uncompactedBLASBuffer.Get() : nullptr;
        RHIBuffer* curveStorage = curveBytes ? mCurveBLASBuffers.back().Get() : nullptr;
        for (size_t i = 0; i < count; ++i)
        {
            bool const curve = curves[i] != 0;
            RHIAccelerationStructureDesc desc{
                .type = RHIAccelerationStructureType::BottomLevel,
                .flags = builds[i].flags,
                .buffer = curve ? curveStorage : meshStorage,
                .offset = resultOffsets[i],
                .size = sizes[i].accelerationStructureSize,
            };
            RHIAccelerationStructure* accelerationStructure = nullptr;
            if (curve)
            {
                uint32_t const slot = FreelistPop(mCurveBLASes, mCurveBLASFreelist);
                state.geometryBLAS[i] = slot;
                mCurveBLASes[slot] = mDevice->CreateAccelerationStructure(desc);
                accelerationStructure = mCurveBLASes[slot].Get();
            }
            else
            {
                state.meshGeometryIndices.push_back(i);
                state.uncompactedBLAS.push_back(mDevice->CreateAccelerationStructure(desc));
                accelerationStructure = state.uncompactedBLAS.back().Get();
            }
            builds[i].scratchBuffer = state.blasScratch.Get();
            builds[i].scratchBufferOffset = scratchOffsets[i];
            builds[i].dstAS = accelerationStructure;
            cmd->BuildAccelerationStructure({{{builds[i]}}});
        }
    }
    if (!state.uncompactedBLAS.empty())
    {
        state.compactionQueries =
            mDevice->CreateQueryPool({.type = RHIDeviceQueryPool::QueryPoolDesc::AccelerationStructureCompactedSize,
                                      .count = static_cast<uint32_t>(state.uncompactedBLAS.size())});
        state.compactionQueries->Reset();
        cmd->BeginTransition();
        cmd->SetBufferTransition(state.uncompactedBLASBuffer.Get(),
                                 {.srcAccess = RHIResourceAccessBits::AccelerationStructureWrite,
                                  .dstAccess = RHIResourceAccessBits::AccelerationStructureRead,
                                  .srcStage = RHIPipelineStageBits::AccelerationBuild,
                                  .dstStage = RHIPipelineStageBits::AccelerationBuild});
        cmd->EndTransition();
        Vector<RHIAccelerationStructure*> pointers(mAllocator);
        pointers.reserve(state.uncompactedBLAS.size());
        for (auto const& accelerationStructure : state.uncompactedBLAS)
            pointers.push_back(accelerationStructure.Get());
        cmd->WriteAccelerationStructureCompactedSize(pointers, state.compactionQueries.Get(), 0);
        state.needsCompaction = true;
    }
    cmd->End();

    state.completionTimeline = mDevice->CreateSemaphore(true);
    RHIDeviceQueue::TimelinePair signal{state.completionTimeline.Get(), 1u};
    ImmediateSubmitDesc finalSubmit = submitDesc;
    finalSubmit.timelineSignals = {&signal, 1};
    state.blasContext->Submit(finalSubmit);
    state.nextSemaphoreTimeline = state.completionTimeline.Get();
    state.nextSemaphoreTimelineValue = 1u;
}

void GPUScene::Details::SubmitBLASCompaction(UploadBatchState& state)
{
    CHECK(state.needsCompaction);
    auto compactSizes = state.compactionQueries->GetResults();
    CHECK(compactSizes.size() == state.meshGeometryIndices.size());
    Vector<uint32_t> offsets(compactSizes.size(), mAllocator);
    uint32_t compactBytes = 0;
    for (size_t i = 0; i < compactSizes.size(); ++i)
    {
        offsets[i] = compactBytes = AlignUp(compactBytes, 256u);
        compactBytes += static_cast<uint32_t>(compactSizes[i]);
    }
    LOG(GPUScene, LogDebug, "GPUScene compacting {} BLASes", compactSizes.size());
    auto compactBuffer = mDevice->CreateBuffer({
        .resource = {.userData = kRTASAllocationTag},
        .usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::DeviceAddress |
            RHIBufferUsageBits::AccelerationStructureStorage,
        .size = compactBytes,
    });
    RHICommandList* cmd = state.blasContext->Get();
    cmd->Begin();
    {
        std::lock_guard<Mutex> lock(mUploadStateMutex);
        mBLASBuffers.push_back(std::move(compactBuffer));
        RHIBuffer* storage = mBLASBuffers.back().Get();
        for (size_t i = 0; i < state.meshGeometryIndices.size(); ++i)
        {
            size_t const geometryIndex = state.meshGeometryIndices[i];
            RHIAccelerationStructureDesc desc{
                .type = RHIAccelerationStructureType::BottomLevel,
                .flags = RHIAccelerationStructureBuildFlagsBits::PreferFastTrace |
                    RHIAccelerationStructureBuildFlagsBits::AllowCompaction,
                .buffer = storage,
                .offset = offsets[i],
                .size = static_cast<uint32_t>(compactSizes[i]),
            };
            uint32_t const slot = FreelistPop(mBLASes, mBLASFreelist);
            state.geometryBLAS[geometryIndex] = slot;
            mBLASes[slot] = mDevice->CreateAccelerationStructure(desc);
            cmd->CopyAccelerationStructure(state.uncompactedBLAS[i].Get(), mBLASes[slot].Get(), true);
        }
    }
    cmd->End();
    RHIDeviceQueue::TimelinePair signal{state.completionTimeline.Get(), 2u};
    state.blasContext->Submit({.timelineSignals = {&signal, 1}});
    state.nextSemaphoreTimelineValue = 2u;
    state.needsCompaction = false;
}

void GPUScene::Details::AllocateDynamicBLAS(Geometry& g)
{
    bool const curve = g.type == kGSInstanceTypeCurve;
    uint32_t const vertexOffset = curve ? g.curve.vertices.offset : g.mesh.vertices.offset;
    uint32_t const vertexCount = curve ? g.curve.vertices.count : g.mesh.vertices.count;
    uint32_t const indexOffset = curve ? g.curve.indices.offset : g.mesh.indices.offset;
    uint32_t const indexCount = curve ? g.curve.indices.count : g.mesh.indices.count;
    uint32_t const vertexStride = curve ? sizeof(FCurveDOTSVertex) : sizeof(FQVertex);
    auto vertices = mDynamicPrimitive->Resolve(vertexOffset, uint64_t(vertexCount) * vertexStride);
    auto indices = mDynamicPrimitive->Resolve(indexOffset, uint64_t(indexCount) * sizeof(uint32_t));
    RHIAccelerationStructureGeometryInfo geo{
        .type = RHIAccelerationGeometryType::Triangles,
        .triangleData = {
            .vertexFormat = RHIResourceFormat::R16G16B16A16SignedFloat,
            .vertexBuffer = vertices.buffer,
            .vertexOffset = static_cast<uint32_t>(vertices.offset),
            .vertexCount = vertexCount,
            .vertexStride = vertexStride,
            .indexFormat = RHIResourceFormat::R32Uint,
            .indexBuffer = indices.buffer,
            .indexOffset = static_cast<uint32_t>(indices.offset),
            .indexCount = indexCount,
        }};
    RHIAccelerationStructureBuildRangeInfo range{.primitiveCount = indexCount / 3};
    RHIAccelerationStructureBuildFlags const flags =
        RHIAccelerationStructureBuildFlagsBits::PreferFastBuild | RHIAccelerationStructureBuildFlagsBits::AllowUpdate;
    RHIAccelerationStructureBuildDesc desc{.type = RHIAccelerationStructureType::BottomLevel,
                                           .flags = flags,
                                           .operation = RHIAccelerationStructureBuildOp::Build,
                                           .geometries = Span<const RHIAccelerationStructureGeometryInfo>{&geo, 1},
                                           .ranges = Span<const RHIAccelerationStructureBuildRangeInfo>{&range, 1}};
    StackArena<4096> sizeInfoArena;
    AllocatorStack sizeInfoScratch(sizeInfoArena);
    auto size = mDevice->GetAccelerationStructureSizeInfo(desc, sizeInfoScratch.Ptr());
    uint32_t const scratchSize = AlignUp(std::max(size.buildScratchSize, size.updateScratchSize), 256u);
    g.dynamicBLASBuffer =
        mDevice->CreateBuffer({.resource = {.userData = kRTASAllocationTag},
                               .usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::DeviceAddress |
                                   RHIBufferUsageBits::AccelerationStructureStorage,
                               .size = AlignUp(size.accelerationStructureSize, 256u)});
    g.dynamicBLASScratch =
        mDevice->CreateBuffer({.resource = {.userData = kRTASAllocationTag},
                               .usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::DeviceAddress,
                               .size = scratchSize,
                               .alignment = 256});
    if (g.blas == UINT32_MAX)
        g.blas = FreelistPop(mBLASes, mBLASFreelist);
    mBLASes[g.blas] = mDevice->CreateAccelerationStructure({.type = RHIAccelerationStructureType::BottomLevel,
                                                            .flags = flags,
                                                            .buffer = g.dynamicBLASBuffer.Get(),
                                                            .offset = 0,
                                                            .size = size.accelerationStructureSize});
    g.dynamicIsBuilt = false;
}

void GPUScene::Details::BuildBLAS(RHICommandList* cmd)
{
    std::lock_guard<Mutex> residencyLock(mUploadStateMutex);
    CHECK_MSG(!mDynamicIsUpdate,
              "BuildBLAS recorded while a dynamic update is still in progress "
              "(call EndDynamicGeometryUpdate before the refit pass)");
    mLastRefitCount = 0;
    mLastRebuildCount = 0;
    if (mDynamicGeometries.empty())
        return;
    bool any = false;
    for (uint32_t slot : mDynamicGeometries)
    {
        Geometry& g = mGeometry[slot];
        if (!g.live || !g.dynamic || g.blas == UINT32_MAX || !g.dirty)
            continue;
        bool const periodic = g.dynamicLastRebuildFrame >= kGPUSceneDynamicRebuildRate;
        bool const rebuild = !g.dynamicIsBuilt || g.dynamicIndicesDirty || periodic;
        if (rebuild)
            g.dynamicLastRebuildFrame = 0;
        else
            ++g.dynamicLastRebuildFrame;
        ++mLastRefitCount;
        mLastRebuildCount += rebuild ? 1u : 0u;
        bool const curve = g.type == kGSInstanceTypeCurve;
        uint32_t const vertexOffset = curve ? g.curve.vertices.offset : g.mesh.vertices.offset;
        uint32_t const vertexCount = curve ? g.curve.vertices.count : g.mesh.vertices.count;
        uint32_t const indexOffset = curve ? g.curve.indices.offset : g.mesh.indices.offset;
        uint32_t const indexCount = curve ? g.curve.indices.count : g.mesh.indices.count;
        uint32_t const vertexStride = curve ? sizeof(FCurveDOTSVertex) : sizeof(FQVertex);
        auto vertices = mDynamicPrimitive->Resolve(vertexOffset, uint64_t(vertexCount) * vertexStride);
        auto indices = mDynamicPrimitive->Resolve(indexOffset, uint64_t(indexCount) * sizeof(uint32_t));
        RHIAccelerationStructureGeometryInfo geo{
            .type = RHIAccelerationGeometryType::Triangles,
            .triangleData = {
                .vertexFormat = RHIResourceFormat::R16G16B16A16SignedFloat,
                .vertexBuffer = vertices.buffer,
                .vertexOffset = static_cast<uint32_t>(vertices.offset),
                .vertexCount = vertexCount,
                .vertexStride = vertexStride,
                .indexFormat = RHIResourceFormat::R32Uint,
                .indexBuffer = indices.buffer,
                .indexOffset = static_cast<uint32_t>(indices.offset),
                .indexCount = indexCount,
            }};
        RHIAccelerationStructureBuildRangeInfo range{.primitiveCount = indexCount / 3};
        RHIAccelerationStructureBuildDesc desc{.type = RHIAccelerationStructureType::BottomLevel,
                                               .flags = RHIAccelerationStructureBuildFlagsBits::PreferFastBuild |
                                                   RHIAccelerationStructureBuildFlagsBits::AllowUpdate,
                                               .operation = rebuild ? RHIAccelerationStructureBuildOp::Build
                                                                    : RHIAccelerationStructureBuildOp::Update,
                                               .geometries = Span<const RHIAccelerationStructureGeometryInfo>{&geo, 1},
                                               .ranges = Span<const RHIAccelerationStructureBuildRangeInfo>{&range, 1}};
        desc.scratchBuffer = g.dynamicBLASScratch.Get();
        desc.scratchBufferOffset = 0;
        desc.dstAS = mBLASes[g.blas].Get();
        if (!rebuild)
            desc.srcAS = mBLASes[g.blas].Get();
        cmd->BuildAccelerationStructure(Span<const RHIAccelerationStructureBuildDesc>{&desc, 1});
        g.dirty = false;
        g.dynamicIndicesDirty = false;
        g.dynamicIsBuilt = true;
        any = true;
    }
    if (!any)
        return;
    cmd->BeginTransition();
    for (uint32_t slot : mDynamicGeometries)
    {
        Geometry const& g = mGeometry[slot];
        if (g.live && g.dynamic && g.blas != UINT32_MAX)
            cmd->SetAccelerationStructureTransition(mBLASes[g.blas].Get(),
                                                    {.srcAccess = RHIResourceAccessBits::AccelerationStructureWrite,
                                                     .dstAccess = RHIResourceAccessBits::AccelerationStructureRead,
                                                     .srcStage = RHIPipelineStageBits::AccelerationBuild,
                                                     .dstStage = RHIPipelineStageBits::AccelerationBuild});
    }
    cmd->EndTransition();
}

uint32_t GPUScene::Details::CountLiveInstances() const { return static_cast<uint32_t>(owner.mCommittedInstances.size()); }

uint32_t GPUScene::Details::CountTLASInstances() const
{
    uint32_t numLightInstances = 0;
    for (const auto& light : owner.mCommittedLights)
    {
        if (IsIntersectableLight(light))
            numLightInstances++;
    }
    uint32_t numInstances = CountLiveInstances();
    CHECK_MSG(numInstances <= UINT32_MAX - numLightInstances,
              "TLAS instance count overflow: {} scene instances and {} light instances", numInstances,
              numLightInstances);
    uint32_t const surfaces = numInstances + numLightInstances;
    CHECK(owner.GetVolumeCount() <= (1u << 24) && owner.GetVolumeCount() <= UINT32_MAX - surfaces);
    return surfaces + owner.GetVolumeCount();
}


void GPUScene::Details::EnsureTLASCapacity(uint32_t totalInstances)
{
    if (totalInstances == 0)
        return;
    CHECK_MSG(totalInstances <= UINT32_MAX / mTLASInstanceStride,
              "TLAS instance byte count overflow: {} instances with stride {}", totalInstances, mTLASInstanceStride);
    RHIAccelerationStructureGeometryInstanceData instance{
        // Only queried for build sizes; no instance data is read here.
        .instanceBuffer = mTLASInstances.GetPageTable(), .instanceOffset = 0, .totalPrimitives = totalInstances};
    RHIAccelerationStructureGeometryInfo geometry{.type = RHIAccelerationGeometryType::Instances,
                                                  .instanceData = instance};
    RHIAccelerationStructureBuildRangeInfo range{.primitiveCount = totalInstances};
    RHIAccelerationStructureBuildDesc desc{.type = RHIAccelerationStructureType::TopLevel,
                                           .flags = kTLASBuildFlags,
                                           .operation = RHIAccelerationStructureBuildOp::Build,
                                           .geometries = Span<const RHIAccelerationStructureGeometryInfo>{&geometry, 1},
                                           .ranges = Span<const RHIAccelerationStructureBuildRangeInfo>{&range, 1}};
    StackArena<4096> sizeInfoArena;
    AllocatorStack sizeInfoScratch(sizeInfoArena);
    auto* device = mDevice;
    auto size = device->GetAccelerationStructureSizeInfo(desc, sizeInfoScratch.Ptr());
    size_t requiredTLASSize = static_cast<size_t>(AlignUp(size.accelerationStructureSize, 256u));
    size_t requiredScratchSize =
        static_cast<size_t>(AlignUp(std::max(size.buildScratchSize, size.updateScratchSize), 256u));
    CHECK_MSG(requiredTLASSize <= mTLASBuffer->mDesc.size && requiredScratchSize <= mScratchBufferTLAS->mDesc.size,
              "TLAS for {} instances needs {:.1f} MB (scratch {:.1f} MB) but the pre-allocated budget is "
              "{:.1f} MB (scratch {:.1f} MB). Increase GPUSceneDesc::tlasBudget / tlasScratchBudget.",
              totalInstances, requiredTLASSize / 1e6, requiredScratchSize / 1e6, mTLASBuffer->mDesc.size / 1e6,
              mScratchBufferTLAS->mDesc.size / 1e6);
}

GPUScene::TLASBuildResult GPUScene::Details::BuildTLAS(RHICommandList* cmd, bool update)
{
    // Bake views own their TLAS but borrow every BLAS, including procedural shapes.
    auto& assets = *owner.Assets().mImpl;
    std::lock_guard<Mutex> residencyLock(assets.mUploadStateMutex);
    mUploadRetirement.BeginEpoch();
    // Fixed-domain texture animation updates the volume table or texels only.
    if (update && mTLASBuilt && !mTLASDirty && mDynamicGeometries.empty())
        return TLASBuildResult::Built;
    auto GeometryReady = [&](uint32_t resourceIndex) -> bool
    {
        if (resourceIndex >= assets.mGeometry.size())
            return false;
        Geometry const& g = assets.mGeometry[resourceIndex];
        if (!g.live || g.state != ResourceState::Ready)
            return false;
        if (g.dynamic && !g.dynamicIsBuilt)
            return false;
        return g.blas != UINT32_MAX;
    };

    uint32_t capacityInstances = CountTLASInstances();
    EnsureTLASCapacity(capacityInstances);

    uint32_t lightInstances = 0;
    for (GSLight const& light : owner.mCommittedLights)
    {
        if (IsIntersectableLight(light))
            ++lightInstances;
    }
    uint32_t readyInstances = 0;
    for (GSInstance const& inst : owner.mCommittedInstances)
        if (GeometryReady(inst.resourceIndex))
            ++readyInstances;
    uint32_t totalInstances = readyInstances + lightInstances + owner.GetVolumeCount();
    if (!mTLASBuilt || totalInstances != owner.mLastTLASInstancesCount)
    {
        update = false;
        owner.mLastTLASInstancesCount = totalInstances;
    }

    auto ConvertInstance = [&](GSInstance const& src, uint32_t instanceID) -> RHIAccelerationStructureGeometryInstance
    {
        RHIAccelerationStructureGeometryInstance res{
            .instanceID = instanceID,
        };
        if ((src.type & kGSInstanceTypeMask) == kGSInstanceTypeCurve)
        {
            res.mask = to_integer(GSRayMask::Curve);
            res.shaderBindingTableRecordOffset = kCurveSBTOffset;
            res.flags = RHIAccelerationGeometryInstanceFlagsBits::TriangleCullDisable;
        }
        else
        {
            res.mask = to_integer(GSRayMask::Mesh);
            // Ray queries cull back faces in object space. Match raster's world-space winding.
            if (src.type & to_integer(GSInstanceFlagsBits::DoubleSided))
                res.flags = RHIAccelerationGeometryInstanceFlagsBits::TriangleCullDisable;
            else
            {
                bool const mirrored = (src.scale.x < 0) ^ (src.scale.y < 0) ^ (src.scale.z < 0);
                bool const cullFront = (src.type & to_integer(GSInstanceFlagsBits::CullFront)) != 0;
                if (mirrored != cullFront)
                    res.flags = RHIAccelerationGeometryInstanceFlagsBits::TriangleFlipFacing;
            }
        }
        if (src.type & to_integer(GSInstanceFlagsBits::Opaque))
            res.flags |= RHIAccelerationGeometryInstanceFlagsBits::ForceOpaque;
        // Apply glTF T * R * S: scale in object space, then rotate.
        mat3 basis = transpose(mat3_cast(src.rotation) * mat3(scale(src.scale)));
        std::memcpy(res.transformBasisRowMajor[0], &basis[0], sizeof(float) * 3);
        std::memcpy(res.transformBasisRowMajor[1], &basis[1], sizeof(float) * 3);
        std::memcpy(res.transformBasisRowMajor[2], &basis[2], sizeof(float) * 3);
        res.transformTranslation[0] = src.transform.x;
        res.transformTranslation[1] = src.transform.y;
        res.transformTranslation[2] = src.transform.z;
        return res;
    };

    auto ConvertLight = [&](const GSLight* src, uint32_t lightIndex) -> RHIAccelerationStructureGeometryInstance
    {
        RHIAccelerationStructureGeometryInstance res{
            .instanceID = lightIndex | (1u << 23),
            .mask = to_integer(GSRayMask::Light),
        };
        uint32_t type = src->flags & kGSLightTypeMask;
        if (type == kGSLightTypePoint || type == kGSLightTypeSpot)
        {
            mat3 basis(src->params.x);
            std::memcpy(res.transformBasisRowMajor[0], &basis[0], sizeof(float) * 3);
            std::memcpy(res.transformBasisRowMajor[1], &basis[1], sizeof(float) * 3);
            std::memcpy(res.transformBasisRowMajor[2], &basis[2], sizeof(float) * 3);
            res.transformTranslation[0] = src->position.x;
            res.transformTranslation[1] = src->position.y;
            res.transformTranslation[2] = src->position.z;
            res.blas = assets.mSphereBLAS.Get();
            res.shaderBindingTableRecordOffset = kSphereLightSBTOffset;
            return res;
        }

        float3 u = src->dpdu;
        float3 v = src->dpdv;
        if (type == kGSLightTypeDisk)
        {
            u *= src->params.x;
            v *= src->params.y;
        }
        float3 crossUV = cross(u, v);
        CHECK_MSG(length(crossUV) > 0.0f, "Area light has zero surface area");
        float3 n = normalize(crossUV);
        mat3 basis = transpose(mat3(u, v, n));
        std::memcpy(res.transformBasisRowMajor[0], &basis[0], sizeof(float) * 3);
        std::memcpy(res.transformBasisRowMajor[1], &basis[1], sizeof(float) * 3);
        std::memcpy(res.transformBasisRowMajor[2], &basis[2], sizeof(float) * 3);
        res.transformTranslation[0] = src->position.x;
        res.transformTranslation[1] = src->position.y;
        res.transformTranslation[2] = src->position.z;
        res.blas = (type == kGSLightTypeDisk) ? assets.mDiskBLAS.Get() : assets.mRectBLAS.Get();
        res.shaderBindingTableRecordOffset = (type == kGSLightTypeDisk) ? kDiskLightSBTOffset : kRectLightSBTOffset;
        return res;
    };

    uint32_t const instanceBytes = mTLASInstanceStride * std::max(totalInstances, 1u);
    auto [pInstances, instancesOffset] = mTLASInstances.Allocate(instanceBytes, 16u);
    auto instanceRange = mTLASInstances.Resolve(instancesOffset, instanceBytes);
    if (totalInstances > 0)
    {
        for (uint32_t i = 0; i < owner.mCommittedInstances.size(); ++i)
        {
            GSInstance const& inst = owner.mCommittedInstances[i];
            if (!GeometryReady(inst.resourceIndex))
                continue;
            Geometry const* g = &assets.mGeometry[inst.resourceIndex];
            // Ray queries index the scene buffer and compare with raster pick IDs.
            // An earlier instance can still be waiting for its BLAS.
            auto data = ConvertInstance(inst, i);
            data.blas = (!g->dynamic && g->type == kGSInstanceTypeCurve)
                ? assets.mCurveBLASes[g->blas].Get() : assets.mBLASes[g->blas].Get();
            pInstances += mDevice->WriteAccelerationStructureInstanceData(data, pInstances);
        }
        // The analytic sphere BLAS is a single procedural [-1,1]^3 AABB.
        // A disjoint ray mask makes the custom index local to the volume table.
        for (uint32_t i = 0; i < owner.GetVolumeCount(); ++i)
        {
            auto const& v = owner.mCommittedVolumes[i];
            RHIAccelerationStructureGeometryInstance data{
                .blas = assets.mSphereBLAS.Get(), .instanceID = i, .mask = to_integer(GSRayMask::Volume)};
            auto world = v.TextureToWorld();
            auto center = world * float4(.5f, .5f, .5f, 1);
            for (int row = 0; row < 3; ++row)
            {
                for (int col = 0; col < 3; ++col)
                    data.transformBasisRowMajor[row][col] = .5f * world[col][row];
                data.transformTranslation[row] = center[row];
            }
            pInstances += mDevice->WriteAccelerationStructureInstanceData(data, pInstances);
        }
        for (uint32_t i = 0; i < owner.mCommittedLights.size(); ++i)
        {
            GSLight const& light = owner.mCommittedLights[i];
            if (IsIntersectableLight(light))
            {
                auto data = ConvertLight(&light, i);
                pInstances += mDevice->WriteAccelerationStructureInstanceData(data, pInstances);
            }
        }
    }
    RHIAccelerationStructureGeometryInstanceData instance{.instanceBuffer = instanceRange.buffer,
                                                          .instanceOffset = static_cast<uint32_t>(instanceRange.offset),
                                                          .totalPrimitives = totalInstances};
    RHIAccelerationStructureGeometryInfo geometry{.type = RHIAccelerationGeometryType::Instances,
                                                  .instanceData = instance};
    RHIAccelerationStructureBuildRangeInfo range{.primitiveCount = totalInstances};
    RHIAccelerationStructureBuildDesc desc{.type = RHIAccelerationStructureType::TopLevel,
                                           .flags = kTLASBuildFlags,
                                           .operation = update ? RHIAccelerationStructureBuildOp::Update
                                                               : RHIAccelerationStructureBuildOp::Build,
                                           .geometries = Span<const RHIAccelerationStructureGeometryInfo>{&geometry, 1},
                                           .ranges = Span<const RHIAccelerationStructureBuildRangeInfo>{&range, 1}};
    desc.scratchBuffer = mScratchBufferTLAS.Get();
    desc.scratchBufferOffset = 0;
    desc.dstAS = owner.mTLAS.Get();
    if (update)
        desc.srcAS = owner.mTLAS.Get();
    cmd->BuildAccelerationStructure({{{desc}}});
    mTLASBuilt = true;
    mTLASDirty = false;
    return TLASBuildResult::Built;
}
