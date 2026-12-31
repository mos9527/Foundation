#pragma once
#include <Core/Atomic.hpp>
#include <Core/AtomicQueue.hpp>
#include <Core/Hash.hpp>
#include <Core/Thread.hpp>
#include <Renderer/GPUScene.hpp>
#include <Renderer/LightBVH.hpp>
#include <Renderer/Shaders/MaterialBins.h>
#include <thread>
#include "GPUSceneBuffer.hpp"

template <typename T>
using UploadGPUPagedBuffer = GPUSceneBuffers::UploadBuffer<T>;
using PrimitivePageBuffer = GPUSceneBuffers::PagedBuffer<char, GS_PRIMITIVE_PAGE_SHIFT>;
using UploadBytePageBuffer = GPUSceneBuffers::UploadBuffer<char, GS_PRIMITIVE_PAGE_SHIFT>;

struct GPUScene::Details
{
    using Result = GPUScene::Result;
    using UpdateResult = GPUScene::UpdateResult;
    using GPUSceneTables = GPUScene::GPUSceneTables;
    using MemoryStat = GPUScene::MemoryStat;
    using PagePoolStat = GPUScene::PagePoolStat;
    using TLASBuildResult = GPUScene::TLASBuildResult;
    inline static const RHIAccelerationStructureBuildFlags kTLASBuildFlags =
        RHIAccelerationStructureBuildFlagsBits::PreferFastTrace |
        RHIAccelerationStructureBuildFlagsBits::AllowUpdate;

    template <typename T>
    static uint32_t FreelistPop(Vector<T>& storage, Vector<uint32_t>& freelist)
    {
        if (!freelist.empty())
        {
            uint32_t slot = freelist.back();
            freelist.pop_back();
            return slot;
        }
        else
        {
            storage.emplace_back();
            return static_cast<uint32_t>(storage.size() - 1);
        }
    }

    static constexpr uint32_t kDynamicSlotPoolShift = 30u;
    static constexpr uint32_t kDynamicSlotIndexMask = (1u << kDynamicSlotPoolShift) - 1u;
    static uint32_t EncodeDynamicSlot(TexturePoolKind pool, uint32_t slot)
    {
        return (static_cast<uint32_t>(pool) << kDynamicSlotPoolShift) | (slot & kDynamicSlotIndexMask);
    }
    static TexturePoolKind DecodeDynamicPool(uint32_t encoded)
    {
        return static_cast<TexturePoolKind>(encoded >> kDynamicSlotPoolShift);
    }
    static uint32_t DecodeDynamicIndex(uint32_t encoded) { return encoded & kDynamicSlotIndexMask; }
    static TexturePoolKind ClassifyTexturePool(RHITextureDimension dimension)
    {
        if (dimension == RHITextureDimension::E3D)
            return TexturePoolKind::E3D;
        if (dimension == RHITextureDimension::ECube)
            return TexturePoolKind::ECube;
        CHECK_MSG(dimension == RHITextureDimension::E2D || dimension == RHITextureDimension::E2DArray,
                  "Unsupported bindless texture view dimension {}", static_cast<uint32_t>(dimension));
        return TexturePoolKind::E2D;
    }

    struct TextureUploadLayout
    {
        uint32_t blockBytes, offsetAlignment;
    };
    static TextureUploadLayout GetTextureUploadLayout(FTextureHeader const& metadata);
    static size_t TextureSubresourceFootprint(FTextureHeader const& metadata, uint32_t layer, uint32_t mip);

    GPUScene& owner;
    RHIDevice* mDevice{nullptr};
    JobSystem* mJobs{nullptr};
    Allocator* mAllocator{GLOBAL_ALLOC};
    AllocatorStack* mStackAlloc{nullptr};

    enum class ResourceState : uint8_t
    {
        Queued,
        Uploading,
        Ready,
        Failed
    };
    // The upload source can disappear after Join. Keep the compact DAG streams needed to cut it again.
    struct LODSource
    {
        Vector<FLODGroup> groups{GLOBAL_ALLOC};
        Vector<float> thresholds{GLOBAL_ALLOC};
        Vector<FMeshlet> meshlets{GLOBAL_ALLOC};
        Vector<uint32_t> vertices{GLOBAL_ALLOC};
        Vector<uint8_t> triangles{GLOBAL_ALLOC};
        struct Position { int16_t xyz[3]; };
        Vector<Position> positions{GLOBAL_ALLOC};
    };
    struct MeshCut
    {
        uint32_t level{}, offset{UINT32_MAX};
        GSMesh header{};
        Vector<FEmissiveMeshlet> emitters{GLOBAL_ALLOC};
    };
    /* Geometry */
    struct Geometry
    {
        uint32_t type{kGSInstanceTypeMesh};
        uint32_t version{0};
        uint32_t offset{0}; // into respective primitive buffer of type in bytes
        uint32_t blas{UINT32_MAX}; // see @ref ResolveBLAS
        ResourceState state{ResourceState::Queued};
        /* --- */
        GSMesh mesh{};
        SharedPtr<const FMeshTopology> topology;
        GSCurveSet curve{};
        Vector<FEmissiveMeshlet> emissiveMeshlets{GLOBAL_ALLOC};
        SharedPtr<const LODSource> lodSource;
        UniquePtr<MeshCut> cut;
        uint32_t ActiveOffset() const { return cut ? cut->offset : offset; }
        bool dynamic{false};
        bool isGpu{false};
        bool dynamicIsBuilt{false};
        bool dynamicIndicesDirty{false};
        uint32_t dynamicLastRebuildFrame{0};
        uint32_t dynamicVtxBytes{0};
        enum Stream : uint8_t { Positions = 1, Indices = 2, Leaves = 4 };
        uint8_t initializedStreams{0}, pendingStreams{0};
        bool HasCompletePose() const
        {
            return initializedStreams == (Positions | Indices | (type == kGSInstanceTypeCurve ? Leaves : 0));
        }
        void MarkStreams(bool positions, bool indices, bool leaves = false)
        {
            pendingStreams |= (positions ? Positions : 0) | (indices ? Indices : 0) | (leaves ? Leaves : 0);
        }
        bool historyDiscontinuous{false};
        uint32_t lastHistoryState{UINT32_MAX};
        RHIDeviceScopedHandle<RHIBuffer> dynamicBLASBuffer;
        RHIDeviceScopedHandle<RHIBuffer> dynamicBLASScratch;
        /* --- */
        bool live{false};
        bool dirty{false}; // BLAS rebuild/refit pending
        bool uploadHeader{false};
    };
    Vector<Geometry> mGeometry;
    Vector<uint32_t> mGeometryFreelist;
    UniquePtr<PrimitivePageBuffer> mPrimitive;
    bool mDirectGeometryUpload{false};
    GPUSceneBuffers::Retirement mUploadRetirement;
    struct RetiredResources
    {
        size_t checkpoint;
        Vector<GeometryHandle> geometry;
        Vector<TextureHandle> textures;
    };
    Vector<RetiredResources> mRetiredResources{mAllocator};
    // Dynamic geometry keeps stable virtual offsets; topology changes require a BLAS rebuild.
    bool mDynamicIsUpdate{false};
    UniquePtr<PrimitivePageBuffer> mDynamicPrimitive;
    UploadBytePageBuffer mDynamicStaging;
    Vector<RHICommandList::CopyBufferRegion> mDynamicUploadRegions;
    struct DynamicTextureUpload
    {
        RHITexture* texture{nullptr};
        RHIBuffer* staging{nullptr};
        bool initialized{false};
        RHICommandList::CopyImageRegion region{};
    };
    Vector<DynamicTextureUpload> mDynamicTextureUploads;
    struct DynamicTextureGPUUpdate
    {
        uint32_t encodedSlot;
        GPUScene::DynamicTextureGPUAccess access;
    };
    Vector<DynamicTextureGPUUpdate> mDynamicTextureGPUUpdates;
    Vector<uint32_t> mDynamicTextures;
    Vector<GPUScene::HistoryDraw> mHistoryDraws;
    struct GeometryStatsEntry
    {
        GSPrimitiveCounts counts;
        bool referenced{};
    };
    Vector<GeometryStatsEntry> mGeometryStats{mAllocator};
    Vector<uint8_t> mReferencedMaterials{mAllocator};
    Vector<uint32_t> mDynamicGeometries; // index into mGeometry
    uint32_t mLastRefitCount{0};
    uint32_t mLastRebuildCount{0};
    uint32_t mMeshletGlobalCounter{0};
    struct KeyedPose
    {
        uint64_t id;
        GeometryHandle geometry;
        uint32_t materialIndex;
        GSInstancePose current, previous;
    };
    Vector<uint64_t> mMotionIDs;
    Vector<KeyedPose> mRenderedPoses, mPendingPoses;
    Vector<GSInstancePose> mPreviousPoseRows;
    uint64_t mSceneSample{0};
    uint64_t mInstanceHistoryHash{kFNV1a64OffsetBasis};
    Vector<float3> mAreaLightHistory{mAllocator}; // Last hashed width, height and power in sorted area-light order.
    uint64_t mLightHistoryHash{kFNV1a64OffsetBasis};
    uint64_t mSunMotionLightHash{kFNV1a64OffsetBasis};
    uint64_t mSunMotionProbeHash{};
    uint64_t mDynamicHistoryRevision{0};
    bool mPosesPending{false}, mHoldMotionHistory{false};
    void ResolveInstanceHistory(GPUSceneTables const& tables, UpdateResult& result);
    UploadGPUPagedBuffer<GSInstancePose> mPreviousPoseBuffer;
    UploadGPUPagedBuffer<GSInstance> mInstanceBuffer;
    UploadGPUPagedBuffer<GSMaterial> mMaterialBuffer;
    UploadGPUPagedBuffer<GSRasterMaterial> mRasterMaterialBuffer;

    // Light BVH
    bool mLightBVHNeedsRefit{false};
    UploadGPUPagedBuffer<GSLight> mLightBuffer;
    UploadGPUPagedBuffer<GSFogVolume> mVolumeBuffer;
    UploadGPUPagedBuffer<GSReflectionProbe> mReflectionProbeBuffer;
    struct ProbeSlot
    {
        uint32_t version{};
        FProbeVolume volume;
    };
    Vector<ProbeSlot> mProbeSlots{mAllocator};
    uint32_t mProbeVersion{};
    UniquePtr<UploadGPUPagedBuffer<GSProbeVolume>> mProbeVolumes;
    // Relighting replaces only the staging pages for the seven lighting planes.
    UniquePtr<UploadGPUPagedBuffer<uint32_t>> mProbeAtlasStaging;
    struct ProbeAtlasImages
    {
        uint32_t slots[10]{}; // Seven RGB SH planes, optional three sky SH planes.
        uint32_t count{};
        Span<const uint32_t> Slots() const { return {slots, count}; }
        size_t checkpoint{};
    };
    ProbeAtlasImages mProbeAtlasImages;
    Vector<ProbeAtlasImages> mRetiredProbeAtlases{mAllocator};
    Vector<DynamicTextureUpload> mProbeAtlasUploads{mAllocator}, mProbeStaticUploads{mAllocator};
    uint3 mProbeAtlasExtent{};
    bool mProbeAtlasInitialized{};
    void ResizeProbeAtlas(uint3 extent, bool sky);
    struct ProbeAtlasPacking
    {
        uint3 extent{};
        Vector<uint32_t> l0;
        Vector<uint16_t> bands, sky;
        bool hasSky{};
        explicit ProbeAtlasPacking(Allocator* a) : l0(a), bands(a), sky(a) {}
    };
    UniquePtr<UploadGPUPagedBuffer<uint32_t>> mProbeSpatial;
    ProbeVolumeHandle mProbeLayout{};
    GSProbeVolume mProbeRow{};
    bool PrepareProbes(GPUSceneTables const& tables, UpdateResult& res, ProbeAtlasPacking& atlas);
    void CommitProbes(GPUSceneTables const& tables, UpdateResult& res, ProbeAtlasPacking const& atlas);
    UploadGPUPagedBuffer<GSEmissiveCluster> mEmissiveClusterBuffer;
    UploadGPUPagedBuffer<GSLightBVHNode> mLightBVHNodeBuffer;
    Vector<LightBVHRefitLevel> mLightBVHRefitLevels;
    UploadGPUPagedBuffer<uint32_t> mLightBVHLightIndexBuffer;
    UploadGPUPagedBuffer<uint2> mLightBVHBitmaskBuffer;
    UploadGPUPagedBuffer<uint32_t> mLightBVHGlobalIndexBuffer;
    UploadGPUPagedBuffer<uint32_t> mLightBVHNodeIndexBuffer;

    // BLAS
    Vector<RHIDeviceScopedHandle<RHIAccelerationStructure>> mBLASes;
    // Compaction batches share storage. A slot keeps the batch alive through its last retired BLAS.
    using BLASStorage = SharedPtr<RHIDeviceScopedHandle<RHIBuffer>>;
    Vector<BLASStorage> mBLASBuffers;
    struct LODChange
    {
        GeometryHandle handle;
        uint32_t level{};
        UniquePtr<MeshCut> cut;
        uint32_t blas{UINT32_MAX};
    };
    struct RetiredCut
    {
        size_t checkpoint;
        uint32_t blas, offset;
    };
    Vector<RetiredCut> mRetiredCuts{mAllocator};
    Vector<LODChange> mLODPending{mAllocator};
    size_t mLODNext{};
    uint64_t mLODRevision{};
    float mLODRequested{}, mLODActive{};
    Result mLODResult{Result::Ready};
    bool mLODRestart{}, mIncludeEmitters{};
    uint32_t mBakeViews{};
    void RequestLODRebuild();
    void ReleaseCut(uint32_t blas, uint32_t offset);
    void PublishCuts();
    void UpdateRayTables(GPUSceneTables const& tables, UpdateResult& res);
    Result PollLOD();

    Vector<uint32_t> mBLASFreelist;
    Vector<RHIDeviceScopedHandle<RHIAccelerationStructure>> mCurveBLASes;
    Vector<RHIDeviceScopedHandle<RHIBuffer>> mCurveBLASBuffers;
    Vector<uint32_t> mCurveBLASFreelist;

    // Light BSDF BLAS (procedural)
    RHIDeviceScopedHandle<RHIBuffer> mLightGeometryBuffer;
    RHIDeviceScopedHandle<RHIAccelerationStructure> mRectBLAS;
    RHIDeviceScopedHandle<RHIAccelerationStructure> mDiskBLAS;
    RHIDeviceScopedHandle<RHIAccelerationStructure> mSphereBLAS;
    RHIDeviceScopedHandle<RHIBuffer> mLightBLASBuffer;

    // TLAS
    bool mTLASBuilt{false};
    bool mTLASDirty{true};
    uint64_t mVolumeBoundsHash{0};
    uint32_t mTLASInstanceStride{0};
    RHIDeviceScopedHandle<RHIBuffer> mTLASBuffer, mScratchBufferTLAS;
    UploadBytePageBuffer mTLASInstances;
    void EnsureTLASCapacity(uint32_t totalInstances);
    uint32_t CountLiveInstances() const;
    uint32_t CountTLASInstances() const;

    [[nodiscard]] Geometry* ResolveGeometry(GeometryHandle handle);
    [[nodiscard]] Geometry const* ResolveGeometry(GeometryHandle handle) const;
    void FreeGeometry(uint32_t slot);

    /* Textures */
    BindlessPool mTexture2DPool;
    BindlessPool mTexture3DPool;
    BindlessPool mTextureCubePool;
    struct Texture
    {
        uint32_t version{0};
        bool live{false};
        bool pinned{false}; // do not recycle. used for LUTs, defaults, and env map.
        bool resident{false}; // readable by device
        bool opaqueAlpha{};
        bool dynamicTexture{false};
        bool isGpu{false};
        bool initialized{false};
        RHITextureDesc textureDesc{};
        RHITextureScopedHandle<RHITextureView> storageView;
    };
    struct StreamTexture
    {
        FBlobDeserializer blobs;
        FSerializedTexture source;
        uint32_t generation, tail, first, physical, wanted;
        uint32_t lastPrimary{}, lastSecondary{}, secondaryHits{};
        size_t tailBytes{}, detailBytes{};
        Array<size_t, 32> allocationBytes{};
        uint32_t retryFrame{}, primaryMip{}, secondaryMip{};
        bool tailVisible{};
    };
    struct MipUpload
    {
        uint32_t logical, generation, physical, first, mip, row{};
        size_t completion{}, bytes{};
        bool finished{}, cancelled{};
    };
    struct TextureFrame
    {
        RHIDeviceScopedHandle<RHIBuffer> buffer, host;
        Vector<uint32_t> generations{GLOBAL_ALLOC};
        UniquePtr<ImmediateContext> publish, readback;
        RHIDeviceScopedHandle<RHIDeviceSemaphore> timeline;
        size_t sequence{};
        size_t checkpoint{};
        uint32_t serial{}, count{};
        bool feedback{};
    };
    Map<uint32_t, StreamTexture> streams;
    struct RetiredImage { uint32_t physical; size_t bytes, checkpoint; };
    Vector<RetiredImage> retiredImages;
    Optional<MipUpload> mipUpload;
    UniquePtr<GPUSceneBuffers::Retirement> textureRetirement;
    UniquePtr<ImmediateUpload> mipStaging;
    struct RetiredStaging { UniquePtr<ImmediateUpload> staging; size_t checkpoint; };
    Vector<RetiredStaging> retiredMipStaging;
    TextureFrame textureFrames[4];
    int currentTextureFrame{-1};
    uint32_t textureSerial{}, feedbackCycle{};
    bool fixedSnapshot{}, streamDirty{}, previousFixed{};
    uint64_t textureResidencyRevision{};
    uint32_t firstAutoFrame{};
    uint32_t lastFixedMip{}, lastBudget{};
    struct FixedTextureFailure
    {
        uint32_t mip, budgetMiB;
        String message;
    };
    Optional<FixedTextureFailure> fixedTextureFailure;
    TextureStreamingStats streamStats{};
    void DropStream(uint32_t id);
    void ReadFeedback(TextureFrame& frame);
    void SubmitFeedbackReadback(TextureFrame& frame);
    void PublishTextureFrame(TextureFrame& frame, bool newTails);
    void RetireDetail(uint32_t id, StreamTexture& texture);
    bool StartMipUpload(bool fixed, String& error);
    void PumpMipUpload(bool fixed, String& error);
    TextureStreamingStats TextureStats() const;
    bool FixedMipReady() const;
    String FixedTextureBudgetError();
    bool TickTextures(bool fixed, String& error);
    Vector<Texture> mTexture2DSlots;
    Vector<Texture> mTexture3DSlots;
    Vector<Texture> mTextureCubeSlots;
    [[nodiscard]] Vector<Texture>& TextureSlots(TexturePoolKind pool)
    {
        if (pool == TexturePoolKind::E3D) return mTexture3DSlots;
        if (pool == TexturePoolKind::ECube) return mTextureCubeSlots;
        return mTexture2DSlots;
    }
    [[nodiscard]] Vector<Texture> const& TextureSlots(TexturePoolKind pool) const
    {
        if (pool == TexturePoolKind::E3D) return mTexture3DSlots;
        if (pool == TexturePoolKind::ECube) return mTextureCubeSlots;
        return mTexture2DSlots;
    }
    [[nodiscard]] BindlessPool& TexturePool(TexturePoolKind pool)
    {
        if (pool == TexturePoolKind::E3D) return mTexture3DPool;
        if (pool == TexturePoolKind::ECube) return mTextureCubePool;
        return mTexture2DPool;
    }
    [[nodiscard]] BindlessPool const& TexturePool(TexturePoolKind pool) const
    {
        if (pool == TexturePoolKind::E3D) return mTexture3DPool;
        if (pool == TexturePoolKind::ECube) return mTextureCubePool;
        return mTexture2DPool;
    }
    void FreeTextureSlot(TexturePoolKind pool, uint32_t slot);
    [[nodiscard]] BindlessPool& SelectTexturePool(RHITextureDimension viewDimension);
    [[nodiscard]] BindlessPool const& SelectTexturePool(RHITextureDimension viewDimension) const;

    // Uploads
    // Uploads are always queued, and we bump upload/mapped staging/UMA direct addresses for uploaders to memcpy into
    struct PendingGeometryUpload
    {
        GeometryHandle handle{};
        FBlobDeserializer blobs{Span<const unsigned char>{}};
        SharedPtr<const FSerializedMesh> mesh;
        SharedPtr<const FSerializedCurve> curve;
        bool buildBLAS{true};
        size_t footprint{0}; // staging bytes (primitive); 0/1 when direct-mapped.
    };
    struct PendingTextureUpload
    {
        uint32_t index{UINT32_MAX};
        FBlobDeserializer blobs{Span<const unsigned char>{}};
        FSerializedTexture source{};
    };
    struct PendingBufferUpload
    {
        RHIBuffer* dst{nullptr};
        uint32_t dstOffset{0};
        Vector<unsigned char> data{GLOBAL_ALLOC};
    };

    struct BlobCopyTask
    {
        FBlobRef blob{};
        char* dst{nullptr};
        size_t size{0};
        FBlobDeserializer const* blobs{};
    };

    struct UploadBatchState
    {
        explicit UploadBatchState(Allocator* allocator) :
            allocator(allocator), geometry(allocator), textures(allocator), buffers(allocator), writes(allocator),
            scratchArenas(allocator), scratchAllocators(allocator), blasHandles(allocator), geometryBLAS(allocator),
            uploadedTextures(allocator), uncompactedBLAS(allocator), meshGeometryIndices(allocator)
        {
        }
        ~UploadBatchState()
        {
            if (batch.IsValid())
                batch.Abort();
            if (scratchArena.memory)
                allocator->DeallocateArena(scratchArena);
        }

        Allocator* allocator{};
        Vector<PendingGeometryUpload> geometry;
        Vector<PendingTextureUpload> textures;
        Vector<PendingBufferUpload> buffers;
        ImmediateUpload::UploadBatch batch;
        Vector<BlobCopyTask> writes;
        Arena scratchArena{};
        Vector<Arena> scratchArenas;
        Vector<UniquePtr<AllocatorStack>> scratchAllocators;
        Vector<GeometryHandle> blasHandles;
        Vector<uint32_t> geometryBLAS;
        Vector<Pair<uint32_t, TexturePoolKind>> uploadedTextures;
        RHIDeviceScopedHandle<RHIDeviceSemaphore> completionTimeline;
        RHIDeviceScopedHandle<RHIDeviceQueryPool> compactionQueries;
        RHIDeviceScopedHandle<RHIBuffer> uncompactedBLASBuffer;
        Vector<RHIDeviceScopedHandle<RHIAccelerationStructure>> uncompactedBLAS;
        Vector<size_t> meshGeometryIndices;
        UniquePtr<ImmediateContext> blasContext;
        RHIDeviceScopedHandle<RHIBuffer> blasScratch;
        JobHandle prepareJob;
        JobHandle decodeJob;
        JobHandle submitJob;
        RHIDeviceSemaphore* nextSemaphoreTimeline{};
        size_t nextSemaphoreTimelineValue{};
        size_t itemCount{};
        Span<LODChange> lodChanges{};
        Result lodResult{Result::Ready};
        Atomic<bool> submitted{false};
        bool needsCompaction{false};
        bool gpuComplete{false};
    };

    // Async upload queues
    MPMCQueue<PendingGeometryUpload> mUploadGeometryQueue;
    MPMCQueue<PendingTextureUpload> mUploadTextureQueue;
    MPMCQueue<PendingBufferUpload> mUploadBufferQueue;
    Atomic<size_t> mUploadPending{0};
    UniquePtr<ImmediateUpload> mImmediateUpload;
    size_t mImmediateUploadCapacity{};
    UniquePtr<UploadBatchState> mActiveUpload;
    Mutex mUploadDriveMutex;
    mutable Mutex mUploadStateMutex;
    template <typename T>
    void EnqueueUpload(MPMCQueue<T>& queue, T&& item);
    static SharedPtr<const LODSource> ReadLODSource(PendingGeometryUpload const& pending);
    void BuildLODBatch(UploadBatchState& state, float error);
    void EnsureUploadCapacity(size_t stagingBudget);
    bool UploadBatchBegin();
    bool UploadBatchMoveNext(size_t timeout);
    void PrepareUploads(UploadBatchState& state);
    void DecodeUploads(UploadBatchState& state, size_t begin, size_t end, JobContext& context);
    void SubmitUploads(UploadBatchState& state);
    void UploadBatchEnd(UploadBatchState& state); // mark as ready
    void SubmitBLAS(UploadBatchState& state, ImmediateSubmitDesc const& submitDesc);
    void SubmitBLASCompaction(UploadBatchState& state);
    Result ReserveMesh(FSerializedMesh const& src, GSMesh& outHeader, uint32_t& outOffset);
    Result ReserveCurve(FSerializedCurve const& src, GSCurveSet& outHeader, uint32_t& outOffset);
    size_t StageMesh(ImmediateUpload::UploadBatch* batch, FSerializedMesh const& src, GSMesh const& header,
                     uint32_t offset, Vector<BlobCopyTask>& outWrites);
    size_t StageCurve(ImmediateUpload::UploadBatch* batch, FSerializedCurve const& src, GSCurveSet const& header,
                      uint32_t offset, Vector<BlobCopyTask>& outWrites);
    size_t StageTextureSubresource(ImmediateUpload::UploadBatch* batch, FSerializedTexture const& source,
                                   RHITexture* texture, uint32_t layer, uint32_t mip, Vector<BlobCopyTask>& outWrites);
    void FlushDirectGeometryUpload();

    // Paged snapshots; unchanged tables retain their live allocations.
    template <typename T>
    GSOffsetCount UploadTable(UploadGPUPagedBuffer<T>& pages, Span<T> data);
    template <typename T>
    GSOffsetCount UploadTable(UploadGPUPagedBuffer<T>& pages, Span<T> data, uint64_t hash, GSOffsetCount previous,
                              uint64_t previousHash);


    Details(GPUScene& owner, RHIDevice* device, JobSystem* jobs, Allocator* allocator, GPUSceneDesc const& desc,
                 AllocatorStack* frameScratch);
    ~Details();

    /* Mesh */
    Result Upload(FBlobDeserializer* blobs, FSerializedMesh const& source, GeometryHandle& outHandle, MeshUsage usage);
    Result Upload(FImportedMesh const& source, GeometryHandle& outHandle);
    Result Allocate(uint32_t vertexCount, uint32_t indexCount, GeometryHandle& outHandle, bool isGpu, GPUScene::GeometryHistory history);
    Result Allocate(uint32_t vertexCount, uint32_t indexCount, uint32_t leafCount,
                    GeometryHandle& outHandle, bool isGpu, GPUScene::GeometryHistory history);
    Result Allocate(RHITextureDesc const& desc, const char* debugName, TextureHandle& outHandle, bool isGpu);
    /* Curve */
    Result Upload(FBlobDeserializer* blobs, FSerializedCurve const& source, GeometryHandle& outHandle);
    /* Texture */
    Result Upload(FBlobDeserializer* blobs, FSerializedTexture const& source, TextureHandle& outTexture,
                  const char* debugName = nullptr, bool pinned = false, bool opaqueAlpha = false);
    Result Upload(FTexture const& source, TextureHandle& outTexture, const char* debugName = nullptr,
                  bool pinned = false);
    Result UploadEnvironmentMap(FTexture const& source);
    /* Buffer */
    Result Upload(RHIBuffer* dst, Span<const unsigned char> data, uint32_t dstOffset = 0);

    [[nodiscard]] Result Query(GeometryHandle handle) const;
    [[nodiscard]] Result Query(TextureHandle texture) const;
    void Join();
    [[nodiscard]] Result Poll(size_t timeout);

    GPUSceneTables BeginScene(uint32_t instanceCount, uint32_t materialCount, uint32_t lightCount,
                              bool trackInstanceMotion, uint32_t volumeCount);
    UpdateResult EndScene(GPUSceneTables& tables, GPUSceneUpdateFlags flag);

    void DbgGetMemoryStatistics(Vector<MemoryStat>& outStats, Vector<PagePoolStat>* outPages = nullptr) const;
    [[nodiscard]] String DbgGetBufferStatistics() const;

    [[nodiscard]] TLASBuildResult BuildTLAS(RHICommandList* cmd, bool update);
    void Collect();
    void Reset();
    // Dynamic updates
    [[nodiscard]] uint32_t AllocateDynamicStaging(uint32_t size, uint32_t alignment);
    RHIAccelerationStructureGeometryInfo BLASGeometry(Geometry const& g, GSMesh const* cut = nullptr);
    void AllocateDynamicBLAS(Geometry& g);
    [[nodiscard]] bool HasDynamicGeometry() const { return !mDynamicGeometries.empty(); }
    [[nodiscard]] bool HasDynamicTextures() const { return !mDynamicTextures.empty(); }
    [[nodiscard]] bool HasCurveGeometry() const
    {
        for (Geometry const& g : mGeometry)
        {
            if (g.live && g.type == kGSInstanceTypeCurve && g.state == ResourceState::Ready)
                return true;
        }
        return false;
    }
    void BeginDynamicUpdate();
    void UpdateDynamicMeshGPU(GeometryHandle handle, bool updateVertices, bool updateIndices);
    void UpdateDynamicCurveGPU(GeometryHandle handle, bool updateVertices, bool updateIndices, bool updateLeaves);
    void UpdateDynamicMeshCPU(GeometryHandle handle, Span<const FDynamicVertex> vertices, Span<const uint32_t> indices);
    void UpdateDynamicCurveCPU(GeometryHandle handle, Span<const FCurveDOTSVertex> vertices,
                               Span<const uint32_t> indices, Span<const FCurveLeaf> leaves);
    void UpdateDynamicTextureCPU(TextureHandle handle, FTexture const& source);
    [[nodiscard]] uint32_t UpdateDynamicTextureGPU(TextureHandle handle, GPUScene::DynamicTextureGPUAccess access);
    void EndDynamicUpdate();
    void UploadDynamicGeometryCPU(RHICommandList* cmd);
    void CopyTextureUploads(RHICommandList* cmd, Vector<DynamicTextureUpload>& uploads);
    void UploadDynamicTexturesCPU(RHICommandList* cmd);
    void BeginDynamicTextureGPU(RHICommandList* cmd, TexturePoolKind pool, GPUScene::DynamicTextureGPUAccess access);
    void EndDynamicTextureGPU(RHICommandList* cmd, TexturePoolKind pool, GPUScene::DynamicTextureGPUAccess access);
    [[nodiscard]] RHITexture* ResolveDynamicTextureGPU(TextureHandle handle, RHITextureUsage requiredUsage);
    void CompleteDynamicTextureGPU(TextureHandle handle, GPUScene::DynamicTextureGPUAccess access);
    void BuildBLAS(RHICommandList* cmd);
};

template <typename T>
void GPUScene::Details::EnqueueUpload(MPMCQueue<T>& queue, T&& item)
{
    mUploadPending.fetch_add(1, std::memory_order_release);
    while (!queue.Push(std::move(item)))
    {
        // The queue is a scheduling hint, not a scene-size limit. An additive import
        // can exceed its original reservation before the caller next polls for completion.
        (void)Poll(0u);
        std::this_thread::yield();
    }
}
