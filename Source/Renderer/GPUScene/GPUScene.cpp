#include "Details.hpp"
#include <Renderer/Tables/GGX.hpp>
#include <Renderer/Tables/GGX_IOR.hpp>
#include <Renderer/Tables/LTCSheen.hpp>
#include <Renderer/Tables/BlueNoise.hpp>
#include <Renderer/Tables/Sobol.hpp>
#include <algorithm>
#include <bit>
#include <cstring>
#include <iterator>

static constexpr size_t kGPUSceneBufferQueueCapacity = 256u;
static constexpr size_t kMinDirectGeometryUploadHeapSize = 512ull * (1ull << 20);
static constexpr uint32_t kGPUScenePersistentTexture3DBindings = 3u + 7u; // GGX IOR/Inv IOR, sheen LTC and APV planes.
static constexpr uint32_t kGPUSceneDefaultTextureCubeBindings = 64u;
static constexpr uint32_t kGPUSceneTextureBindingSlack = 8u;

GPUScene::GPUScene(RHIDevice* device, JobSystem* jobs, Allocator* allocator, GPUSceneDesc const& desc,
                   AllocatorStack* frameScratch) :
    mCommittedInstances(allocator), mCommittedLights(allocator), mCommittedVolumes(allocator),
    mCommittedReflectionProbes(allocator), mCommittedMaterials(allocator)
{
    mImpl = ConstructUnique<Details>(allocator, *this, device, jobs, allocator, desc, frameScratch);
}

GPUScene::GPUScene(GPUScene& source, Span<const uint32_t> contributors, Span<const GSLight> lights,
                   GPUSceneUpdateFlags flags) :
    mBakeSource(&source), mCommittedInstances(source.mImpl->mAllocator), mCommittedLights(source.mImpl->mAllocator),
    mCommittedVolumes(source.mImpl->mAllocator), mCommittedReflectionProbes(source.mImpl->mAllocator),
    mCommittedMaterials(source.mImpl->mAllocator)
{
    CHECK(!source.mBakeSource && contributors.size() == source.GetInstanceCount() && !lights.empty());
    auto& assets = *source.mImpl;
    {
        std::lock_guard<Mutex> lock(assets.mUploadStateMutex);
        CHECK(assets.mLODResult == Result::Ready && assets.mLODActive == 0.f);
        ++assets.mBakeViews;
    }
    auto* allocator = assets.mAllocator;
    GPUSceneDesc desc{.geometryReserve = 1};
    desc.tlasBudget = uint32_t(assets.mTLASBuffer->mDesc.size);
    desc.tlasScratchBudget = uint32_t(assets.mScratchBufferTLAS->mDesc.size);
    mImpl = ConstructUnique<Details>(allocator, *this, assets.mDevice, assets.mJobs, allocator, desc, nullptr);
    mEnvMapAverageRadiance = source.mEnvMapAverageRadiance;
    mEnvMapIndex = source.mEnvMapIndex;
    mEnvMapSpecularIndex = source.mEnvMapSpecularIndex;

    Vector<uint32_t> materials(source.GetMaterialCount(), UINT32_MAX, allocator);
    uint32_t instanceCount = 0, materialCount = 0;
    for (uint32_t i = 0; i < contributors.size(); ++i)
        if (contributors[i])
        {
            ++instanceCount;
            auto material = source.GetInstance(i).materialIndex;
            CHECK(material < materials.size());
            auto& index = materials[material];
            if (index == UINT32_MAX)
                index = materialCount++;
        }
    auto tables = BeginScene(instanceCount, materialCount, uint32_t(lights.size()), false);
    std::copy(lights.begin(), lights.end(), tables.lights.begin());
    uint32_t dst = 0;
    for (uint32_t i = 0; i < contributors.size(); ++i)
        if (contributors[i])
        {
            auto& row = tables.instances[dst++];
            row = source.GetInstance(i);
            auto material = row.materialIndex;
            row.materialIndex = materials[material];
            tables.materials[row.materialIndex] = source.GetMaterial(material);
        }
    EndScene(tables, flags);
}

GPUScene::Details::Details(GPUScene& owner, RHIDevice* device, JobSystem* jobs, Allocator* allocator,
                           GPUSceneDesc const& desc, AllocatorStack* frameScratch) :
    owner(owner), mDevice(device), mJobs(jobs), mAllocator(allocator), mStackAlloc(frameScratch),
    mUploadRetirement(device, allocator),
    mDynamicStaging(device, allocator, mUploadRetirement, desc.uploadPageSize, "Dynamic Staging"),
    mMotionIDs(allocator), mRenderedPoses(allocator), mPendingPoses(allocator), mPreviousPoseRows(allocator),
    mPreviousPoseBuffer(device, allocator, mUploadRetirement, desc.uploadPageSize, "Previous Instance Poses"),
    mInstanceBuffer(device, allocator, mUploadRetirement, desc.uploadPageSize, "Instances"),
    mMaterialBuffer(device, allocator, mUploadRetirement, desc.uploadPageSize, "Materials"),
    mRasterMaterialBuffer(device, allocator, mUploadRetirement, desc.uploadPageSize, "Raster material bindings"),
    mLightBuffer(device, allocator, mUploadRetirement, desc.uploadPageSize, "Lights"),
    mVolumeBuffer(device, allocator, mUploadRetirement, desc.uploadPageSize, "Volumes"),
    mReflectionProbeBuffer(device, allocator, mUploadRetirement, desc.uploadPageSize, "Reflection probes"),
    mEmissiveClusterBuffer(device, allocator, mUploadRetirement, desc.uploadPageSize, "Emissive Clusters"),
    mLightBVHNodeBuffer(device, allocator, mUploadRetirement, desc.uploadPageSize, "Light BVH Nodes"),
    mLightBVHLightIndexBuffer(device, allocator, mUploadRetirement, desc.uploadPageSize, "Light BVH Light Indices"),
    mLightBVHBitmaskBuffer(device, allocator, mUploadRetirement, desc.uploadPageSize, "Light BVH Bitmasks"),
    mLightBVHGlobalIndexBuffer(device, allocator, mUploadRetirement, desc.uploadPageSize, "Light BVH Global Indices"),
    mLightBVHNodeIndexBuffer(device, allocator, mUploadRetirement, desc.uploadPageSize, "Light BVH Node Indices"),
    mTexture2DPool(device, allocator, {.maxBindings = desc.texturesBudget}),
    mTexture3DPool(device, allocator,
                   {.maxBindings = kGPUScenePersistentTexture3DBindings + kGPUSceneTextureBindingSlack}),
    mTextureCubePool(device, allocator, {.maxBindings = kGPUSceneDefaultTextureCubeBindings}),
    streams(allocator), retiredImages(allocator), retiredMipStaging(allocator),
    mTexture2DSlots(allocator), mTexture3DSlots(allocator), mTextureCubeSlots(allocator), mBLASes(allocator),
    mBLASBuffers(allocator),
    mBLASFreelist(allocator), mCurveBLASes(allocator), mCurveBLASBuffers(allocator), mCurveBLASFreelist(allocator),
    mGeometry(allocator), mGeometryFreelist(allocator), mDynamicUploadRegions(allocator),
    mDynamicTextureUploads(allocator), mDynamicTextureGPUUpdates(allocator), mDynamicTextures(allocator),
    mHistoryDraws(allocator), mDynamicGeometries(allocator),
    mUploadGeometryQueue(std::bit_ceil(static_cast<size_t>(desc.geometryReserve) + 1), allocator),
    mUploadTextureQueue(std::bit_ceil(static_cast<size_t>(desc.texturesBudget) + 1), allocator),
    mUploadBufferQueue(std::bit_ceil(static_cast<size_t>(kGPUSceneBufferQueueCapacity)), allocator),
    mLightBVHRefitLevels(allocator), mTLASInstanceStride(mDevice->WriteAccelerationStructureInstanceData({}, nullptr)),
    mTLASInstances(device, allocator, mUploadRetirement, desc.uploadPageSize, "TLAS Instances", kRTASAllocationTag)
{
    CHECK(mDevice != nullptr);
    CHECK(mJobs != nullptr);
    CHECK(mAllocator != nullptr);
    static_assert(sizeof(GSLightBVHNode) == 32);
#ifndef NDEBUG
    static bool const samplingSelfTestsPassed = [&]
    {
        String error;
        CHECK_MSG(AliasTableRunSelfTests(mAllocator, &error), "Alias table self-test failed: {}", error);
        CHECK_MSG(LightBVHRunBuilderSelfTests(mAllocator, &error), "Light BVH self-test failed: {}", error);
        return true;
    }();
    (void)samplingSelfTestsPassed;
#endif
    mGeometry.reserve(desc.geometryReserve);
    mBLASes.reserve(desc.geometryReserve);
    mBLASBuffers.reserve(desc.geometryReserve);
    mCurveBLASes.reserve(desc.geometryReserve);
    mCurveBLASBuffers.reserve(desc.geometryReserve);
    mTexture2DSlots.reserve(desc.texturesBudget);
    mTexture3DSlots.reserve(kGPUScenePersistentTexture3DBindings + kGPUSceneTextureBindingSlack);
    mTextureCubeSlots.reserve(kGPUSceneDefaultTextureCubeBindings);
    auto caps = mDevice->GetCapabilities();
    size_t minDirectGeometryHeapSize = std::max<size_t>(desc.primitivePageSize, kMinDirectGeometryUploadHeapSize);
    mDirectGeometryUpload = caps.integratedGPU && caps.deviceLocalHostVisibleBuffers &&
        caps.deviceLocalHostVisibleHeapSize >= minDirectGeometryHeapSize;
    RHIBufferDesc geometryDesc{
        .resource = {.heap = RHIDeviceHeapType::Local,
                     .hostAccess = mDirectGeometryUpload ? RHIResourceHostAccess::WriteOnly : RHIResourceHostAccess::Invisible,
                     .shared = true,
                     .userData = kBufferAllocationTag},
        .usage = RHIBufferUsageBits::TransferDestination | RHIBufferUsageBits::StorageBuffer |
            RHIBufferUsageBits::DeviceAddress | RHIBufferUsageBits::AccelerationStructureBuildReadOnly,
        // BLAS transforms need both the page base and the GSMesh offset aligned to 16 bytes.
        .alignment = 16};
    mPrimitive = ConstructUnique<PrimitivePageBuffer>(allocator, device, allocator, desc.primitivePageSize,
                                                    geometryDesc, "Static Geometry");
    geometryDesc.resource.hostAccess = RHIResourceHostAccess::Invisible;
    mDynamicPrimitive = ConstructUnique<PrimitivePageBuffer>(allocator, device, allocator, desc.dynamicGeometryPageSize,
                                                           geometryDesc, "Dynamic Geometry");
    if (mDirectGeometryUpload)
        LOG(GPUScene, LogDebug, "Direct GPU Memory Access available. Uploading geometry pages via direct copy.");
    mTLASBuffer =
        mDevice->CreateBuffer({.resource = {.userData = kRTASAllocationTag},
                               .usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::DeviceAddress |
                                   RHIBufferUsageBits::AccelerationStructureStorage,
                               .size = desc.tlasBudget});
    mScratchBufferTLAS = mDevice->CreateBuffer({
        .resource = {.userData = kRTASAllocationTag},
        .usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::DeviceAddress,
        .size = desc.tlasScratchBudget,
        .alignment = 256, // Aligned to Vulkan spec. Should be large enough for other APIs as well?
    });
    CHECK_MSG(mTLASBuffer->mDesc.size <= UINT32_MAX, "TLAS budget {} exceeds uint32_t range", mTLASBuffer->mDesc.size);
    RHIAccelerationStructureDesc tlasDesc{.type = RHIAccelerationStructureType::TopLevel,
                                          .flags = kTLASBuildFlags,
                                          .buffer = mTLASBuffer.Get(),
                                          .size = static_cast<uint32_t>(mTLASBuffer->mDesc.size)};
    owner.mTLAS = mDevice->CreateAccelerationStructure(tlasDesc);
    if (owner.mBakeSource)
        return;

    owner.mSobolMatricesBuffer =
        mDevice->CreateBuffer({.resource = {.userData = kBufferAllocationTag},
                               .usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::TransferDestination,
                               .size = sizeof(kSobolMatrices32)});
    owner.mSobolMatricesBuffer->DebugSetObjectName("Sobol Matrices");
    // Procedural AABBs
    {
        struct LightAABBs
        {
            RHIAccelerationStructureAABB rect;
            RHIAccelerationStructureAABB disk;
            RHIAccelerationStructureAABB sphere;
        } geo;
        constexpr float kLightAABBThickness = 1e-3f;
        geo.rect = RHIAccelerationStructureAABB{-1.0f, -1.0f, -kLightAABBThickness, 1.0f, 1.0f, kLightAABBThickness};
        geo.disk = geo.rect;
        geo.sphere = RHIAccelerationStructureAABB{-1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f};

        mLightGeometryBuffer = mDevice->CreateBuffer(
            {.resource = {.userData = kBufferAllocationTag},
             .usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::TransferDestination |
                 RHIBufferUsageBits::DeviceAddress | RHIBufferUsageBits::AccelerationStructureBuildReadOnly,
             .size = sizeof(LightAABBs)});

        ImmediateUpload upload(mDevice, sizeof(LightAABBs), RHIDeviceQueueType::Graphics, 1, kBufferAllocationTag);
        {
            ImmediateUpload::UploadBatch batch = upload.BeginBatch();
            char* ptr = batch.Upload(mLightGeometryBuffer.Get(), sizeof(LightAABBs), 0);
            std::memcpy(ptr, &geo, sizeof(LightAABBs));
            batch.End();
        }
        upload.WaitIdle();

        // Build BLAS
        RHIAccelerationStructureGeometryInfo rectGeoInfo{.type = RHIAccelerationGeometryType::AABBs,
                                                         .aabbData = {.aabbBuffer = mLightGeometryBuffer.Get(),
                                                                      .offset = offsetof(LightAABBs, rect),
                                                                      .count = 1,
                                                                      .stride = sizeof(RHIAccelerationStructureAABB)}};
        RHIAccelerationStructureBuildRangeInfo rectRange{.primitiveCount = 1};

        RHIAccelerationStructureGeometryInfo diskGeoInfo{.type = RHIAccelerationGeometryType::AABBs,
                                                         .aabbData = {.aabbBuffer = mLightGeometryBuffer.Get(),
                                                                      .offset = offsetof(LightAABBs, disk),
                                                                      .count = 1,
                                                                      .stride = sizeof(RHIAccelerationStructureAABB)}};
        RHIAccelerationStructureBuildRangeInfo diskRange{.primitiveCount = 1};
        RHIAccelerationStructureGeometryInfo sphereGeoInfo{
            .type = RHIAccelerationGeometryType::AABBs,
            .aabbData = {.aabbBuffer = mLightGeometryBuffer.Get(),
                         .offset = offsetof(LightAABBs, sphere),
                         .count = 1,
                         .stride = sizeof(RHIAccelerationStructureAABB)}};
        RHIAccelerationStructureBuildRangeInfo sphereRange{.primitiveCount = 1};

        RHIAccelerationStructureBuildDesc rectDesc{
            .type = RHIAccelerationStructureType::BottomLevel,
            .flags = RHIAccelerationStructureBuildFlagsBits::PreferFastTrace,
            .operation = RHIAccelerationStructureBuildOp::Build,
            .geometries = Span<const RHIAccelerationStructureGeometryInfo>{&rectGeoInfo, 1},
            .ranges = Span<const RHIAccelerationStructureBuildRangeInfo>{&rectRange, 1}};
        RHIAccelerationStructureBuildDesc diskDesc{
            .type = RHIAccelerationStructureType::BottomLevel,
            .flags = RHIAccelerationStructureBuildFlagsBits::PreferFastTrace,
            .operation = RHIAccelerationStructureBuildOp::Build,
            .geometries = Span<const RHIAccelerationStructureGeometryInfo>{&diskGeoInfo, 1},
            .ranges = Span<const RHIAccelerationStructureBuildRangeInfo>{&diskRange, 1}};
        RHIAccelerationStructureBuildDesc sphereDesc{
            .type = RHIAccelerationStructureType::BottomLevel,
            .flags = RHIAccelerationStructureBuildFlagsBits::PreferFastTrace,
            .operation = RHIAccelerationStructureBuildOp::Build,
            .geometries = Span<const RHIAccelerationStructureGeometryInfo>{&sphereGeoInfo, 1},
            .ranges = Span<const RHIAccelerationStructureBuildRangeInfo>{&sphereRange, 1}};

        StackArena<4096> sizeInfoArena;
        AllocatorStack sizeInfoScratch(sizeInfoArena);
        auto rectSize = mDevice->GetAccelerationStructureSizeInfo(rectDesc, sizeInfoScratch.Ptr());
        sizeInfoScratch.Reset(sizeInfoArena);
        auto diskSize = mDevice->GetAccelerationStructureSizeInfo(diskDesc, sizeInfoScratch.Ptr());
        sizeInfoScratch.Reset(sizeInfoArena);
        auto sphereSize = mDevice->GetAccelerationStructureSizeInfo(sphereDesc, sizeInfoScratch.Ptr());

        uint32_t rectOffset = 0;
        uint32_t diskOffset = AlignUp(rectSize.accelerationStructureSize, 256u);
        uint32_t sphereOffset = AlignUp(diskOffset + diskSize.accelerationStructureSize, 256u);
        uint32_t totalSize = sphereOffset + sphereSize.accelerationStructureSize;

        mLightBLASBuffer =
            mDevice->CreateBuffer({.resource = {.userData = kRTASAllocationTag},
                                   .usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::DeviceAddress |
                                       RHIBufferUsageBits::AccelerationStructureStorage,
                                   .size = totalSize});

        uint32_t scratchSize =
            std::max(std::max(rectSize.buildScratchSize, diskSize.buildScratchSize), sphereSize.buildScratchSize);
        auto scratch =
            mDevice->CreateBuffer({.resource = {.userData = kRTASAllocationTag},
                                   .usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::DeviceAddress,
                                   .size = scratchSize,
                                   .alignment = 256});

        mRectBLAS = mDevice->CreateAccelerationStructure({.type = RHIAccelerationStructureType::BottomLevel,
                                                          .buffer = mLightBLASBuffer.Get(),
                                                          .offset = rectOffset,
                                                          .size = rectSize.accelerationStructureSize});
        mDiskBLAS = mDevice->CreateAccelerationStructure({.type = RHIAccelerationStructureType::BottomLevel,
                                                          .buffer = mLightBLASBuffer.Get(),
                                                          .offset = diskOffset,
                                                          .size = diskSize.accelerationStructureSize});
        mSphereBLAS = mDevice->CreateAccelerationStructure({.type = RHIAccelerationStructureType::BottomLevel,
                                                            .buffer = mLightBLASBuffer.Get(),
                                                            .offset = sphereOffset,
                                                            .size = sphereSize.accelerationStructureSize});

        ImmediateContext ctx(mDevice);
        auto* cmd = ctx.Get();
        cmd->Begin();

        rectDesc.scratchBuffer = scratch.Get();
        rectDesc.scratchBufferOffset = 0;
        rectDesc.dstAS = mRectBLAS.Get();
        cmd->BuildAccelerationStructure({{{rectDesc}}});

        // Each build reads and writes the same scratch range.
        const RHICommandList::TransitionDesc reuseScratch{
            .srcAccess = RHIResourceAccessBits::AccelerationStructureWrite,
            .dstAccess = RHIResourceAccessBits::AccelerationStructureRead |
                         RHIResourceAccessBits::AccelerationStructureWrite,
            .srcStage = RHIPipelineStageBits::AccelerationBuild,
            .dstStage = RHIPipelineStageBits::AccelerationBuild};
        cmd->BeginTransition();
        cmd->SetBufferTransition(scratch.Get(), reuseScratch);
        cmd->EndTransition();

        diskDesc.scratchBuffer = scratch.Get();
        diskDesc.scratchBufferOffset = 0;
        diskDesc.dstAS = mDiskBLAS.Get();
        cmd->BuildAccelerationStructure({{{diskDesc}}});

        cmd->BeginTransition();
        cmd->SetBufferTransition(scratch.Get(), reuseScratch);
        cmd->EndTransition();

        sphereDesc.scratchBuffer = scratch.Get();
        sphereDesc.scratchBufferOffset = 0;
        sphereDesc.dstAS = mSphereBLAS.Get();
        cmd->BuildAccelerationStructure({{{sphereDesc}}});

        cmd->End();
        ctx.Submit();
        ctx.WaitIdle();
    }
    // Upload precomputed LUTs
    {
        auto MakeLUT = [this](const void* data, RHIResourceFormat format, uint32_t width, uint32_t height = 1,
                              uint32_t depth = 1, RHITextureDimension dimension = RHITextureDimension::E2D)
        {
            FTexture tex(GLOBAL_ALLOC);
            tex.Initialize(format, dimension, width, height, depth);
            const auto* bytes = static_cast<const unsigned char*>(data);
            tex.bytes.assign(bytes, bytes + tex.GetSize());
            return tex;
        };
        auto lutE = MakeLUT(kGGXlutE, RHIResourceFormat::R32G32SignedFloat, 32, 32);
        auto lutEavg = MakeLUT(kGGXlutEavg, RHIResourceFormat::R32SignedFloat, 32, 1, 1, RHITextureDimension::E2D);
        auto lutEIOR = MakeLUT(kGGXlutEIOR, RHIResourceFormat::R32SignedFloat, 16, 16, 16, RHITextureDimension::E3D);
        auto lutEIORavg = MakeLUT(kGGXlutEIORavg, RHIResourceFormat::R32SignedFloat, 32, 32);
        auto lutEIORInv =
            MakeLUT(kGGXlutEInvIOR, RHIResourceFormat::R32SignedFloat, 16, 16, 16, RHITextureDimension::E3D);
        auto lutEIORInvavg = MakeLUT(kGGXlutEInvIORavg, RHIResourceFormat::R32SignedFloat, 32, 32);
        auto sheenLtc = MakeLUT(kSheenLTCLut, RHIResourceFormat::R32G32B32A32SignedFloat, 32, 32);
        static_assert(std::has_single_bit(kBlueNoiseSize) && std::has_single_bit(kBlueNoiseFrames));
        auto blueNoise = MakeLUT(kBlueNoise, RHIResourceFormat::R8Unorm, kBlueNoiseSize,
                                  kBlueNoiseSize * kBlueNoiseFrames);
        FTexture foundationDefaultTexture2D(mAllocator);
        foundationDefaultTexture2D.Initialize(RHIResourceFormat::R32G32B32A32SignedFloat, RHITextureDimension::E2D, 1,
                                              1);
        foundationDefaultTexture2D.bytes.assign(foundationDefaultTexture2D.GetSize(), 0u);
        FTexture foundationDefaultTexture2DFloat(mAllocator);
        foundationDefaultTexture2DFloat.Initialize(RHIResourceFormat::R32SignedFloat, RHITextureDimension::E2D, 1, 1);
        foundationDefaultTexture2DFloat.bytes.resize(sizeof(float));
        *reinterpret_cast<float*>(foundationDefaultTexture2DFloat.bytes.data()) = 1.0f;
        FTexture foundationDefaultTextureCube(mAllocator);
        foundationDefaultTextureCube.Initialize(RHIResourceFormat::E5B9G9R9Ufloat, RHITextureDimension::ECube, 1, 1, 1,
                                                1, 6);
        foundationDefaultTextureCube.bytes.assign(foundationDefaultTextureCube.GetSize(), 0u);
        const size_t foundationDefaultBufferFloatSize = sizeof(float);
        owner.mFoundationDefaultBufferFloat =
            mDevice->CreateBuffer({.resource = {.userData = kBufferAllocationTag},
                                   .usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::TransferDestination,
                                   .size = foundationDefaultBufferFloatSize});
        Upload(lutE, owner.mLUTGGXEIndex, nullptr, true);
        Upload(lutEavg, owner.mLUTGGXEavgIndex, nullptr, true);
        Upload(lutEIOR, owner.mLUTGGXEIORIndex, nullptr, true);
        Upload(lutEIORavg, owner.mLUTGGXEIORavgIndex, nullptr, true);
        Upload(lutEIORInv, owner.mLUTGGXEIORInvIndex, nullptr, true);
        Upload(lutEIORInvavg, owner.mLUTGGXEIORInvavgIndex, nullptr, true);
        Upload(sheenLtc, owner.mLUTSheenLTCIndex, nullptr, true);
        Upload(foundationDefaultTexture2D, owner.mFoundationDefaultTexture2DIndex, "_FoundationDefaultTexture2D", true);
        Upload(foundationDefaultTexture2DFloat, owner.mFoundationDefaultTexture2DFloatIndex,
               "_FoundationDefaultTexture2DFloat", true);
        Upload(foundationDefaultTextureCube, owner.mFoundationDefaultTextureCubeIndex, "_FoundationDefaultTextureCube",
               true);
        Upload(blueNoise, owner.mBlueNoiseIndex, "Blue Noise", true);
        const float foundationDefaultBufferFloat = 1.0f;
        Upload(owner.mFoundationDefaultBufferFloat.Get(),
               Span<const unsigned char>(reinterpret_cast<const unsigned char*>(&foundationDefaultBufferFloat),
                                         foundationDefaultBufferFloatSize));
        Upload(owner.mSobolMatricesBuffer.Get(),
               Span<const unsigned char>(reinterpret_cast<const unsigned char*>(kSobolMatrices32),
                                         sizeof(kSobolMatrices32)));
        Join();
    }
}

GPUScene::~GPUScene()
{
    // The owning bake job has already joined its pipeline setup and submission fences.
    if (mBakeSource)
    {
        auto& assets = *mBakeSource->mImpl;
        std::lock_guard<Mutex> lock(assets.mUploadStateMutex);
        --assets.mBakeViews;
        return;
    }
    // The public AS/default resources are destroyed before mImpl, so synchronize here.
    mImpl->Join();
    mImpl->mDevice->WaitIdle();
}

GPUScene::Details::~Details()
{
    Join();
    if (mImmediateUpload)
        mImmediateUpload->WaitIdle();
    // Destroy AS objects before their backing buffers. Page allocators clear themselves.
    mBLASes.clear();
    mCurveBLASes.clear();
    mRectBLAS.Reset();
    mDiskBLAS.Reset();
    mSphereBLAS.Reset();
}

void GPUScene::Details::DbgGetMemoryStatistics(Vector<MemoryStat>& outStats, Vector<PagePoolStat>* outPages) const
{
    auto AddBufferSize = [&](RHIDeviceScopedHandle<RHIBuffer> const& buffer) -> size_t
    {
        if (!buffer)
            return 0;
        return buffer->GetAllocationSize();
    };
    auto AddPages = [&](auto const& buffer)
    {
        size_t bytes;
        if (outPages)
        {
            auto page = buffer.GetStatistics();
            bytes = page.payloadBytes + page.pageTableBytes;
            outPages->push_back({
                .name = buffer.GetDebugName(),
                .physicalPages = page.physicalPages,
                .logicalPages = page.logicalPages,
                .leafTables = page.leafTables,
                .logicalPageBytes = page.logicalPageBytes,
                .capacityBytes = page.capacityBytes,
                .payloadBytes = page.payloadBytes,
                .pageTableBytes = page.pageTableBytes,
                .liveBytes = page.liveBytes,
                .retiredBytes = page.retiredBytes,
                .retiredAllocations = page.retiredAllocations,
            });
        }
        else
            bytes = buffer.GetAllocationSize();
        // Each pool is counted once, including its root and leaves.
        outStats.push_back({Format("{} (Pages + Tables)", buffer.GetDebugName()), bytes});
    };
    auto SumBuffers = [&](auto const& buffers) -> size_t
    {
        size_t bytes = 0;
        for (auto const& buffer : buffers)
            bytes += AddBufferSize(buffer);
        return bytes;
    };

    AddPages(*mPrimitive);
    AddPages(*mDynamicPrimitive);
    AddPages(mDynamicStaging);
    AddPages(mInstanceBuffer);
    AddPages(mPreviousPoseBuffer);
    AddPages(mMaterialBuffer);
    AddPages(mRasterMaterialBuffer);
    AddPages(mLightBuffer);
    AddPages(mVolumeBuffer);
    AddPages(mReflectionProbeBuffer);
    if (mProbeVolumes) AddPages(*mProbeVolumes);
    if (mProbeAtlasStaging) AddPages(*mProbeAtlasStaging);
    if (mProbeSpatial) AddPages(*mProbeSpatial);
    AddPages(mEmissiveClusterBuffer);
    AddPages(mLightBVHNodeBuffer);
    AddPages(mLightBVHLightIndexBuffer);
    AddPages(mLightBVHBitmaskBuffer);
    AddPages(mLightBVHGlobalIndexBuffer);
    AddPages(mLightBVHNodeIndexBuffer);
    AddPages(mTLASInstances);

    auto texture2DStats = mTexture2DPool.GetStats();
    auto texture3DStats = mTexture3DPool.GetStats();
    auto textureCubeStats = mTextureCubePool.GetStats();
    size_t blasBytes = 0;
    HashSet<RHIBuffer*> seen(mAllocator);
    for (auto const& storage : mBLASBuffers)
        if (storage && seen.insert(storage->Get()).second)
            blasBytes += AddBufferSize(*storage);
    size_t curveBLASBytes = SumBuffers(mCurveBLASBuffers);
    size_t tlasBytes = AddBufferSize(mTLASBuffer);
    size_t tlasScratchBytes = AddBufferSize(mScratchBufferTLAS);
    size_t lightBLASBytes = AddBufferSize(mLightBLASBuffer);
    size_t lightGeometryBytes = AddBufferSize(mLightGeometryBuffer);
    size_t sobolBytes = AddBufferSize(owner.mSobolMatricesBuffer);
    size_t defaultBufferBytes = AddBufferSize(owner.mFoundationDefaultBufferFloat);

    outStats.push_back({"Texture2D Pool (Texture)", texture2DStats.ownedTextureBytes});
    outStats.push_back({"Texture3D Pool (Texture)", texture3DStats.ownedTextureBytes});
    outStats.push_back({"TextureCube Pool (Texture)", textureCubeStats.ownedTextureBytes});
    outStats.push_back({"Mesh BLAS (Buffer)", blasBytes});
    outStats.push_back({"Curve BLAS (Buffer)", curveBLASBytes});
    outStats.push_back({"TLAS (Buffer)", tlasBytes});
    outStats.push_back({"TLAS Scratch (Buffer)", tlasScratchBytes});
    outStats.push_back({"Light AS (Buffer)", lightBLASBytes});
    outStats.push_back({"Other GPUScene Buffers (Buffer)", lightGeometryBytes + sobolBytes + defaultBufferBytes});
}

String GPUScene::Details::DbgGetBufferStatistics() const
{
    String res;
    Vector<MemoryStat> stats(GLOBAL_ALLOC);
    Vector<PagePoolStat> pages(GLOBAL_ALLOC);
    DbgGetMemoryStatistics(stats, &pages);
    size_t totalBytes = 0;
    for (auto const& stat : stats)
        totalBytes += stat.bytes;

    auto texture2DStats = mTexture2DPool.GetStats();
    auto texture3DStats = mTexture3DPool.GetStats();
    auto textureCubeStats = mTextureCubePool.GetStats();
    for (auto const& page : pages)
    {
        constexpr float mib = static_cast<float>(1 << 20u);
        size_t const freeBytes = page.capacityBytes - page.liveBytes - page.retiredBytes;
        fmt::format_to(std::back_inserter(res),
                       "{}: {} physical pages, {} logical pages ({} bytes/page), {} leaf tables\n"
                       "  Live {:.2f} MiB, retired {:.2f} MiB ({} allocations), free {:.2f} / {:.2f} MiB capacity; "
                       "payload {:.2f} MiB, page tables {:.1f} KiB\n",
                       page.name, page.physicalPages, page.logicalPages, page.logicalPageBytes, page.leafTables,
                       page.liveBytes / mib, page.retiredBytes / mib, page.retiredAllocations, freeBytes / mib,
                       page.capacityBytes / mib, page.payloadBytes / mib, page.pageTableBytes / 1024.0f);
    }
    fmt::format_to(std::back_inserter(res),
                   "Texture2D Pool: {:.1f} MB owned, {:.1f} MB referenced, used {} / {} bindings, owned {} textures\n",
                   texture2DStats.ownedTextureBytes / static_cast<float>(1 << 20u),
                   texture2DStats.referencedTextureBytes / static_cast<float>(1 << 20u), texture2DStats.activeBindings,
                   texture2DStats.capacity, texture2DStats.ownedTextureBindings);
    fmt::format_to(std::back_inserter(res),
                   "Texture3D Pool: {:.1f} MB owned, {:.1f} MB referenced, used {} / {} bindings, owned {} textures\n",
                   texture3DStats.ownedTextureBytes / static_cast<float>(1 << 20u),
                   texture3DStats.referencedTextureBytes / static_cast<float>(1 << 20u), texture3DStats.activeBindings,
                   texture3DStats.capacity, texture3DStats.ownedTextureBindings);
    fmt::format_to(std::back_inserter(res),
                   "TextureCube Pool: {:.1f} MB owned, {:.1f} MB referenced, used {} / {} bindings, owned {} textures\n",
                   textureCubeStats.ownedTextureBytes / static_cast<float>(1 << 20u),
                   textureCubeStats.referencedTextureBytes / static_cast<float>(1 << 20u),
                   textureCubeStats.activeBindings, textureCubeStats.capacity, textureCubeStats.ownedTextureBindings);
    for (auto const& stat : stats)
        fmt::format_to(std::back_inserter(res), "{}: {:.1f} MB\n", stat.name,
                       stat.bytes / static_cast<float>(1 << 20u));
    fmt::format_to(std::back_inserter(res), "GPUScene Tracked Total: {:.1f} MB",
                   totalBytes / static_cast<float>(1 << 20u));
    return res;
}

void GPUScene::Details::Collect()
{
    Join();
    mDevice->WaitIdle();
    {
        Vector<uint8_t> referenced(mGeometry.size(), 0u, mAllocator);
        for (GSInstance const& inst : owner.mCommittedInstances)
            if (inst.resourceIndex < referenced.size())
                referenced[inst.resourceIndex] = 1u;

        uint32_t freed = 0;
        for (uint32_t slot = 0; slot < mGeometry.size(); ++slot)
        {
            if (mGeometry[slot].live && !referenced[slot])
            {
                FreeGeometry(slot);
                ++freed;
            }
        }
        if (freed)
            LOG(GPUScene, LogDebug, "Collect freed {} unreferenced geometry resources", freed);
    }
    {
        std::lock_guard<Mutex> lock(mUploadStateMutex);
        Vector<uint8_t> referencedTex(mTexture2DSlots.size(), 0u, mAllocator);
        auto MarkTexture = [&](uint32_t index)
        {
            if (index != UINT32_MAX && index < referencedTex.size())
                referencedTex[index] = 1u;
        };
        MarkTexture(owner.mEnvMapIndex.index);
        MarkTexture(owner.mEnvMapMarginalCDFIndex.index);
        MarkTexture(owner.mEnvMapConditionalCDFIndex.index);
        for (GSMaterial const& m : owner.mCommittedMaterials)
        {
            MarkTexture(m.baseColorTexture);
            MarkTexture(m.emissiveTexture);
            MarkTexture(m.metallicRoughnessTexture);
            MarkTexture(m.normalTexture);
            MarkTexture(m.transmissionTexture);
            MarkTexture(m.specularTexture);
            MarkTexture(m.specularColorTexture);
            MarkTexture(m.anisotropyTexture);
            MarkTexture(m.sheenColorTexture);
            MarkTexture(m.sheenRoughnessTexture);
            MarkTexture(m.clearcoatTexture);
            MarkTexture(m.clearcoatRoughnessTexture);
        }
        uint32_t freedTex = 0;
        for (uint32_t slot = 0; slot < mTexture2DSlots.size(); ++slot)
        {
            Texture const& s = mTexture2DSlots[slot];
            if (s.live && !s.pinned && !referencedTex[slot])
            {
                FreeTextureSlot(TexturePoolKind::E2D, slot);
                ++freedTex;
            }
        }
        Vector<uint8_t> referenced3D(mTexture3DSlots.size(), 0u, mAllocator);
        for (auto const& volume : owner.mCommittedVolumes)
        {
            referenced3D[volume.densityTexture] = 1;
            if (volume.nextDensityTexture != UINT32_MAX)
                referenced3D[volume.nextDensityTexture] = 1;
        }
        for (uint32_t slot = 0; slot < mTexture3DSlots.size(); ++slot)
        {
            auto const& texture = mTexture3DSlots[slot];
            if (texture.live && !texture.pinned && !referenced3D[slot])
            {
                FreeTextureSlot(TexturePoolKind::E3D, slot);
                ++freedTex;
            }
        }
        Vector<uint8_t> referencedCube(mTextureCubeSlots.size(), 0u, mAllocator);
        if (owner.mEnvMapSpecularIndex.index != UINT32_MAX &&
            owner.mEnvMapSpecularIndex.index < referencedCube.size())
            referencedCube[owner.mEnvMapSpecularIndex.index] = 1;
        for (auto const& probe : owner.mCommittedReflectionProbes)
            if (probe.texture != UINT32_MAX && probe.texture < referencedCube.size())
                referencedCube[probe.texture] = 1;
        for (uint32_t slot = 0; slot < mTextureCubeSlots.size(); ++slot)
        {
            auto const& texture = mTextureCubeSlots[slot];
            if (texture.live && !texture.pinned && !referencedCube[slot])
            {
                FreeTextureSlot(TexturePoolKind::ECube, slot);
                ++freedTex;
            }
        }
        if (freedTex)
            LOG(GPUScene, LogDebug, "Collect freed {} unreferenced textures", freedTex);
    }
}

void GPUScene::Details::Reset()
{
    Join();
    if (mImmediateUpload)
        mImmediateUpload->WaitIdle();
    mDevice->WaitIdle();
    mActiveUpload.reset();
    mRetiredResources.clear();
    mRetiredCuts.clear();
    mLODPending.clear();
    mLODNext = 0;
    mLODRequested = mLODActive = 0;
    mLODResult = Result::Ready;
    mLODRestart = mIncludeEmitters = false;
    ++mLODRevision;
    PendingGeometryUpload g;
    while (mUploadGeometryQueue.Pop(g))
    {
    }
    PendingTextureUpload t;
    while (mUploadTextureQueue.Pop(t))
    {
    }
    PendingBufferUpload b;
    while (mUploadBufferQueue.Pop(b))
    {
    }
    mUploadPending.store(0, std::memory_order_release);
    mUploadRetirement.BeginEpoch();
    mDynamicStaging.Reset();
    mTLASInstances.Reset();
    mDynamicUploadRegions.clear();
    mDynamicTextureUploads.clear();
    mDynamicIsUpdate = false;
    mBLASes.clear();
    mBLASBuffers.clear();
    mBLASFreelist.clear();
    mCurveBLASes.clear();
    mCurveBLASBuffers.clear();
    mCurveBLASFreelist.clear();
    mGeometry.clear();
    mGeometryFreelist.clear();
    owner.mCommittedInstances.clear();
    owner.mCommittedLights.clear();
    owner.mCommittedVolumes.clear();
    owner.mCommittedReflectionProbes.clear();
    owner.mCommittedMaterials.clear();
    mMaterialBuffer.Reset();
    mRasterMaterialBuffer.Reset();
    mInstanceBuffer.Reset();
    mPreviousPoseBuffer.Reset();
    mRenderedPoses.clear();
    mPendingPoses.clear();
    mPosesPending = mHoldMotionHistory = false;
    ++mDynamicHistoryRevision;
    mLightBuffer.Reset();
    mVolumeBuffer.Reset();
    mReflectionProbeBuffer.Reset();
    mProbeSlots.clear();
    mProbeHandles.clear();
    if (mProbeVolumes) mProbeVolumes->Reset();
    if (mProbeAtlasStaging) mProbeAtlasStaging->Reset();
    if (mProbeSpatial) mProbeSpatial->Reset();
    if (mProbeAtlasExtent.x)
        for (auto slot : mProbeAtlasImages.Slots())
            mTexture3DPool.Free(slot);
    for (auto const& retired : mRetiredProbeAtlases)
        for (auto slot : retired.Slots())
            mTexture3DPool.Free(slot);
    mRetiredProbeAtlases.clear();
    mProbeAtlasUploads.clear();
    mProbeStaticUploads.clear();
    mProbeAtlasImages = {};
    mProbeAtlasExtent = {};
    mProbeAtlasInitialized = false;
    mProbeRows.clear();
    mProbeLayoutHash = 0;
    mEmissiveClusterBuffer.Reset();
    mLightBVHNodeBuffer.Reset();
    mLightBVHLightIndexBuffer.Reset();
    mLightBVHBitmaskBuffer.Reset();
    mLightBVHGlobalIndexBuffer.Reset();
    mLightBVHNodeIndexBuffer.Reset();
    mLightBVHRefitLevels.clear();
    mLightBVHNeedsRefit = false;
    owner.mLastUpdateResult = {};
    mMeshletGlobalCounter = 0;
    owner.mLastTLASInstancesCount = 0;
    mTLASBuilt = false;
    mPrimitive->Clear();
    if (mDynamicPrimitive)
        mDynamicPrimitive->Clear();
    mDynamicGeometries.clear();
    mHistoryDraws.clear();
    owner.mEnvMapPrefilteredMips = 0u;
    for (auto& c : owner.mEnvSHCoeffs)
        c = float3(0.0f);
}

GPUScene::Result GPUScene::Upload(FBlobDeserializer* blobs, FSerializedMesh const& source, GeometryHandle& outHandle,
                                  MeshUsage usage)
{
    return mImpl->Upload(blobs, source, outHandle, usage);
}

GPUScene::Result GPUScene::Upload(FImportedMesh const& source, GeometryHandle& outHandle)
{
    return mImpl->Upload(source, outHandle);
}

GPUScene::Result GPUScene::Upload(FBlobDeserializer* blobs, FSerializedCurve const& source, GeometryHandle& outHandle)
{
    return mImpl->Upload(blobs, source, outHandle);
}

GPUScene::Result GPUScene::Allocate(uint32_t vertexCount, uint32_t indexCount, GeometryHandle& outHandle, bool isGpu,
                                    GeometryHistory history)
{
    return mImpl->Allocate(vertexCount, indexCount, outHandle, isGpu, history);
}

GPUScene::Result GPUScene::Allocate(uint32_t vertexCount, uint32_t indexCount, uint32_t leafCount,
                                    GeometryHandle& outHandle, bool isGpu, GeometryHistory history)
{
    return mImpl->Allocate(vertexCount, indexCount, leafCount, outHandle, isGpu, history);
}

GPUScene::Result GPUScene::Allocate(RHITextureDesc const& desc, TextureHandle& outHandle, bool isGpu, const char* debugName)
{
    return mImpl->Allocate(desc, debugName, outHandle, isGpu);
}

GPUScene::Result GPUScene::Upload(FBlobDeserializer* blobs, FSerializedTexture const& source, TextureHandle& outTexture,
                                  const char* debugName, bool pinned)
{
    return mImpl->Upload(blobs, source, outTexture, debugName, pinned);
}

GPUScene::Result GPUScene::Upload(FTexture const& source, TextureHandle& outTexture, const char* debugName, bool pinned)
{
    return mImpl->Upload(source, outTexture, debugName, pinned);
}

GPUScene::Result GPUScene::Upload(RHIBuffer* dst, Span<const unsigned char> data, uint32_t dstOffset)
{
    return mImpl->Upload(dst, data, dstOffset);
}

GPUScene::Result GPUScene::Query(GeometryHandle handle) const { return mImpl->Query(handle); }
GPUScene::Result GPUScene::Query(TextureHandle texture) const { return mImpl->Query(texture); }
void GPUScene::Join() { mImpl->Join(); }
GPUScene::Result GPUScene::Poll(size_t timeout) { return mImpl->Poll(timeout); }
GPUScene::Result GPUScene::UploadEnvironmentMap(FTexture const& source) { return mImpl->UploadEnvironmentMap(source); }

GPUScene::GPUSceneTables GPUScene::BeginScene(uint32_t instanceCount, uint32_t materialCount, uint32_t lightCount,
                                              bool trackInstanceMotion, uint32_t volumeCount, uint32_t probeCount)
{
    return mImpl->BeginScene(instanceCount, materialCount, lightCount, trackInstanceMotion, volumeCount, probeCount);
}
void GPUScene::ResolveGeometry(GeometryHandle handle, uint32_t& outPrimitiveOffset, uint32_t& outPrimitiveType,
                               GSInstanceFlags& outPrimitiveFlags) const
{
    std::lock_guard<Mutex> residencyLock(mImpl->mUploadStateMutex);
    GPUScene::Details::Geometry* g = mImpl->ResolveGeometry(handle);
    CHECK_MSG(g, "ResolveGeometry on an invalid geometry handle");
    outPrimitiveOffset = g->offset;
    outPrimitiveType = g->type;
    outPrimitiveFlags = g->dynamic ? GSInstanceFlagsBits::Dynamic : GSInstanceFlagsBits{};
}
GPUScene::UpdateResult GPUScene::EndScene(GPUSceneTables& tables, GPUSceneUpdateFlags flag) { return mImpl->EndScene(tables, flag); }
void GPUScene::DbgGetMemoryStatistics(Vector<MemoryStat>& outStats, Vector<PagePoolStat>* outPages) const
{
    std::lock_guard<Mutex> residencyLock(mImpl->mUploadStateMutex);
    mImpl->DbgGetMemoryStatistics(outStats, outPages);
}
String GPUScene::DbgGetBufferStatistics() const
{
    std::lock_guard<Mutex> residencyLock(mImpl->mUploadStateMutex);
    return mImpl->DbgGetBufferStatistics();
}
GPUScene::TLASBuildResult GPUScene::BuildTLAS(RHICommandList* cmd, bool update)
{
    return mImpl->BuildTLAS(cmd, update);
}
void GPUScene::Collect() { mImpl->Collect(); }
void GPUScene::Reset() { mImpl->Reset(); }

bool GPUScene::HasDynamicGeometry() const { return mImpl->HasDynamicGeometry(); }
bool GPUScene::HasDynamicTextures() const { return mImpl->HasDynamicTextures(); }
bool GPUScene::HasCurveGeometry() const { return mImpl->HasCurveGeometry(); }

void GPUScene::BeginDynamicUpdate() { mImpl->BeginDynamicUpdate(); }
void GPUScene::UpdateDynamicMeshGPU(GeometryHandle handle, bool updateVertices, bool updateIndices)
{
    mImpl->UpdateDynamicMeshGPU(handle, updateVertices, updateIndices);
}
void GPUScene::UpdateDynamicCurveGPU(GeometryHandle handle, bool updateVertices, bool updateIndices, bool updateLeaves)
{
    mImpl->UpdateDynamicCurveGPU(handle, updateVertices, updateIndices, updateLeaves);
}
void GPUScene::UpdateDynamicMeshCPU(GeometryHandle handle, Span<const FDynamicVertex> vertices,
                                    Span<const uint32_t> indices)
{
    mImpl->UpdateDynamicMeshCPU(handle, vertices, indices);
}
void GPUScene::UpdateDynamicCurveCPU(GeometryHandle handle, Span<const FCurveDOTSVertex> vertices,
                                     Span<const uint32_t> indices, Span<const FCurveLeaf> leaves)
{
    mImpl->UpdateDynamicCurveCPU(handle, vertices, indices, leaves);
}
void GPUScene::UpdateDynamicTextureCPU(TextureHandle handle, FTexture const& source)
{
    mImpl->UpdateDynamicTextureCPU(handle, source);
}
uint32_t GPUScene::UpdateDynamicTextureGPU(TextureHandle handle, DynamicTextureGPUAccess access)
{
    return mImpl->UpdateDynamicTextureGPU(handle, access);
}
void GPUScene::EndDynamicUpdate() { mImpl->EndDynamicUpdate(); }
void GPUScene::UploadDynamicGeometryCPU(RHICommandList* cmd) { mImpl->UploadDynamicGeometryCPU(cmd); }
void GPUScene::UploadDynamicTexturesCPU(RHICommandList* cmd) { mImpl->UploadDynamicTexturesCPU(cmd); }
void GPUScene::BeginDynamicTextureGPU(RHICommandList* cmd, TexturePoolKind pool, DynamicTextureGPUAccess access)
{
    mImpl->BeginDynamicTextureGPU(cmd, pool, access);
}
void GPUScene::EndDynamicTextureGPU(RHICommandList* cmd, TexturePoolKind pool, DynamicTextureGPUAccess access)
{
    mImpl->EndDynamicTextureGPU(cmd, pool, access);
}
RHITexture* GPUScene::ResolveDynamicTextureGPU(TextureHandle handle, RHITextureUsage requiredUsage) const
{
    return mImpl->ResolveDynamicTextureGPU(handle, requiredUsage);
}
void GPUScene::CompleteDynamicTextureGPU(TextureHandle handle, DynamicTextureGPUAccess access)
{
    mImpl->CompleteDynamicTextureGPU(handle, access);
}
void GPUScene::BuildBLAS(RHICommandList* cmd) { mImpl->BuildBLAS(cmd); }
uint32_t GPUScene::GetDynamicRefitCount() const { return mImpl->mLastRefitCount; }
uint32_t GPUScene::GetDynamicRebuildCount() const { return mImpl->mLastRebuildCount; }

RHIBuffer* GPUScene::GetPrimitiveBuffer() const { return Assets().mImpl->mPrimitive->GetPageTable(); }
RHIBuffer* GPUScene::GetDynamicPrimitiveBuffer() const { return Assets().mImpl->mDynamicPrimitive->GetPageTable(); }
RHIBuffer* GPUScene::GetDynamicStagingBuffer() const { return mImpl->mDynamicStaging.GetPageTable(); }
RHIBuffer* GPUScene::GetPreviousPoseBuffer() const { return mImpl->mPreviousPoseBuffer.GetPageTable(); }
RHIBuffer* GPUScene::GetInstanceBuffer() const { return mImpl->mInstanceBuffer.GetPageTable(); }
RHIBuffer* GPUScene::GetMaterialBuffer() const { return mImpl->mMaterialBuffer.GetPageTable(); }
RHIBuffer* GPUScene::GetVolumeBuffer() const { return mImpl->mVolumeBuffer.GetPageTable(); }
RHIBuffer* GPUScene::GetReflectionProbeBuffer() const { return mImpl->mReflectionProbeBuffer.GetPageTable(); }
GPUScene::ProbeAtlasInfo GPUScene::GetProbeAtlasInfo(uint32_t volume) const
{
    CHECK(volume < GetProbeVolumeCount());
    return {mLastUpdateResult.probeHash, mLastUpdateResult.probeVolumes.offset + volume,
            mImpl->mProbeRows[volume].atlasBase, mImpl->mProbeAtlasExtent};
}
RHIBuffer* GPUScene::GetLightBuffer() const { return mImpl->mLightBuffer.GetPageTable(); }
RHIBuffer* GPUScene::GetEmissiveClusterBuffer() const { return mImpl->mEmissiveClusterBuffer.GetPageTable(); }
RHIBuffer* GPUScene::GetLightBVHNodeBuffer() const { return mImpl->mLightBVHNodeBuffer.GetPageTable(); }
RHIBuffer* GPUScene::GetLightBVHLightIndexBuffer() const { return mImpl->mLightBVHLightIndexBuffer.GetPageTable(); }
RHIBuffer* GPUScene::GetLightBVHBitmaskBuffer() const { return mImpl->mLightBVHBitmaskBuffer.GetPageTable(); }
RHIBuffer* GPUScene::GetLightBVHGlobalIndexBuffer() const { return mImpl->mLightBVHGlobalIndexBuffer.GetPageTable(); }
RHIBuffer* GPUScene::GetLightBVHNodeIndexBuffer() const { return mImpl->mLightBVHNodeIndexBuffer.GetPageTable(); }
bool GPUScene::NeedsLightBVHRefit() const { return mImpl->mLightBVHNeedsRefit; }
uint32_t GPUScene::GetLightBVHRefitLevelCount() const
{
    return static_cast<uint32_t>(mImpl->mLightBVHRefitLevels.size());
}
uint32_t GPUScene::GetLightBVHRefitLevelOffset(uint32_t level) const
{
    CHECK(level < mImpl->mLightBVHRefitLevels.size());
    return mImpl->mLightBVHRefitLevels[level].offset;
}
uint32_t GPUScene::GetLightBVHRefitLevelNodeCount(uint32_t level) const
{
    CHECK(level < mImpl->mLightBVHRefitLevels.size());
    return mImpl->mLightBVHRefitLevels[level].count;
}
uint32_t GPUScene::GetLightBVHFirstNodeIndex() const { return mLastUpdateResult.lightBVH.nodeIndices.offset; }
GSOffsetCount GPUScene::GetLightBVHNodes() const { return mLastUpdateResult.lightBVH.nodes; }
GSOffsetCount GPUScene::GetLightBVHDistantNodes() const { return mLastUpdateResult.lightBVH.distantNodes; }
BindlessPool* GPUScene::GetTexture2DPool() { return &Assets().mImpl->mTexture2DPool; }
BindlessPool* GPUScene::GetTexture3DPool() { return &Assets().mImpl->mTexture3DPool; }
BindlessPool* GPUScene::GetTextureCubePool() { return &Assets().mImpl->mTextureCubePool; }
BindlessPool const* GPUScene::GetTexture2DPool() const { return &Assets().mImpl->mTexture2DPool; }
BindlessPool const* GPUScene::GetTexture3DPool() const { return &Assets().mImpl->mTexture3DPool; }
BindlessPool const* GPUScene::GetTextureCubePool() const { return &Assets().mImpl->mTextureCubePool; }
