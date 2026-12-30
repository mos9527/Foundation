#pragma once
#include <Core/Allocator.hpp>
#include <Core/AllocatorStack.hpp>
#include <Core/JobSystem.hpp>
#include <Core/Logging.hpp>
#include <RenderCore/Bindless.hpp>
#include <RenderCore/ImmediateContext.hpp>
#include <cstddef>
#include <Resource/Material.hpp>
#include <Resource/Serialization.hpp>
#include <Resource/ProbeVolume.hpp>
#include "Curve.hpp"
#include "Mesh.hpp"
#include "Precompute.hpp"
#include "Shaders/Flags.h"
#include "Shaders/FogVolume.h"
#include "Shaders/GPUSceneData.h"
#include "Texture.hpp"

using namespace Math;
using namespace RenderCore;
struct RendererUBO;

// Must match the procedural hit-group bindings in Render/Pathtracer.cpp.
inline constexpr uint32_t kRectLightSBTOffset = 3u;
inline constexpr uint32_t kDiskLightSBTOffset = 4u;
inline constexpr uint32_t kCurveSBTOffset = 5u;
inline constexpr uint32_t kSphereLightSBTOffset = 6u;


struct GeometryHandle
{
    uint32_t index{~0u};
    uint32_t version{0};
    [[nodiscard]] bool IsValid() const { return index != ~0u; }
};

struct ProbeVolumeHandle
{
    uint32_t index{~0u}, version{};
    [[nodiscard]] bool IsValid() const { return index != ~0u; }
    bool operator==(ProbeVolumeHandle const&) const = default;
};

enum class TexturePoolKind : uint8_t
{
    E2D = 0,
    E3D = 1,
    ECube = 2,
};

struct TextureHandle
{
    uint32_t index{~0u};
    uint32_t version{0};
    TexturePoolKind pool{TexturePoolKind::E2D};
    [[nodiscard]] bool IsValid() const { return index != ~0u; }
};

BITMASK_ENUM_BEGIN(GSData, uint8_t)
Mesh = 1 << 0 
BITMASK_ENUM_END()

static_assert(sizeof(FCurveDOTSVertex) == 8);

struct GPUSceneDesc
{
    // Minimum physical page sizes, not scene budgets. Pages are allocated lazily and
    // oversized allocations receive a contiguous multi-page buffer. Existing offsets stay valid.
    uint32_t primitivePageSize = 16u << 20u;
    uint32_t dynamicGeometryPageSize = 1u << 20u;
    uint32_t uploadPageSize = 64u << 10u; // Scene tables, dynamic staging and TLAS instance data
    uint32_t texturesBudget = static_cast<uint32_t>(1e3); // Bindless texture descriptors (not buffer pages)
    uint32_t geometryReserve = static_cast<uint32_t>(1e4); // CPU reservation / upload queue hint, not a limit
    // Acceleration structures require contiguous storage; these reservations are separate from scene pages.
    uint32_t tlasBudget = 16u << 20u;
    uint32_t tlasScratchBudget = 32u << 20u;
};

BITMASK_ENUM_BEGIN(GPUSceneUpdateFlags, uint32_t)
LBVH_IncludeEmissiveClusters = 1 << 0,
HoldMotionHistory = 1 << 1, // Re-expose the last scene pose pair from the inspection camera.
BITMASK_ENUM_END()

constexpr GPUSceneUpdateFlagsBits kDefaultGPUSceneUpdateFlags =
            GPUSceneUpdateFlagsBits::LBVH_IncludeEmissiveClusters;

// The table includes unused slots. All other counters count distinct referenced slots.
// Feature counts may overlap and conservatively include potentially active textured materials.
struct GSMaterialStats
{
    uint32_t materialCount{}, referencedMaterialCount{};
    uint32_t shaderBlockCounts[kMaterialShaderBlockCount]{};
    uint32_t unknownShaderBlockCount{};
    uint32_t subsurfaceCount{}, transmissiveCount{}, emissiveCount{};
    uint32_t alphaTestedCount{}, blendedCount{};
};

// Original LOD0 mesh data and cooked curve leaves. Excludes curve proxy triangles.
struct GSPrimitiveCounts
{
    uint32_t vertexCount{}, triangleCount{}, curveSegmentCount{};
};

struct GSGeometryStats
{
    // Resource counts are distinct across the submitted instances. Dynamic counts are subsets.
    uint32_t meshCount{}, curveCount{}, dynamicMeshCount{}, dynamicCurveCount{};
    uint32_t instanceCount{}, meshInstanceCount{}, curveInstanceCount{};
    // Primitive totals include each placement. Adjacent leaves can share an endpoint position.
    uint64_t vertexCount{}, triangleCount{}, curveSegmentCount{}, curveEndpointCount{};

    void AddPrimitives(GSPrimitiveCounts counts)
    {
        vertexCount += counts.vertexCount;
        triangleCount += counts.triangleCount;
        curveSegmentCount += counts.curveSegmentCount;
        curveEndpointCount += 2ull * counts.curveSegmentCount;
    }
};

class GPUScene
{
public:
    // Raster-only variants share the original instance's ray geometry and never enter a TLAS.
    enum class MeshUsage { RasterAndRayTracing, RasterOnly };
    enum class GeometryHistory { None, KeepPositionHistory };

    using HistoryCapture = GSHistoryCapture;

    enum class DynamicTextureGPUAccess
    {
        UAV,
        RTV
    };
    enum class Result
    {
        Ready,
        InProgress,
        InvalidInput,
        InvalidHandle,
        OutOfMemory,
        DecodeFailed,
        Cancelled, 
    };

    [[nodiscard]] static size_t CalculateMeshPrimitiveSize(FSerializedMesh const& src);
    [[nodiscard]] static size_t CalculateCurvePrimitiveSize(FSerializedCurve const& src);

    GPUScene(RHIDevice* device, JobSystem* jobs, Allocator* allocator, GPUSceneDesc const& desc,
             AllocatorStack* frameScratch = nullptr);
    // Immutable bake tables, light distribution and TLAS. The source owns geometry,
    // BLASes and texture residency until all submissions using this view retire.
    GPUScene(GPUScene& source, Span<const uint32_t> contributors, Span<const GSLight> lights, GPUSceneUpdateFlags flags);
    ~GPUScene();

    Result Upload(FBlobDeserializer* blobs, FSerializedMesh const& source, GeometryHandle& outHandle,
                  MeshUsage usage = MeshUsage::RasterAndRayTracing);
    Result Upload(FImportedMesh const& source, GeometryHandle& outHandle);

    /**
     * @brief Allocates a dynamic geometry handle.
     * @param history KeepPositionHistory retains local positions (and curve leaves) before per-frame edits.
     * @param isGpu Whether the dynamic geometry is GPU-local. See @ref UpdateDynamicMeshCPU, @ref UpdateDynamicMeshGPU.
     */
    Result Allocate(uint32_t vertexCount, uint32_t indexCount, GeometryHandle& outHandle, bool isGpu = false,
                    GeometryHistory history = GeometryHistory::None);
    Result Allocate(uint32_t vertexCount, uint32_t indexCount, uint32_t leafCount, GeometryHandle& outHandle,
                    bool isGpu = false, GeometryHistory history = GeometryHistory::None);
    Result Allocate(RHITextureDesc const& desc, TextureHandle& outHandle, bool isGpu = false, const char* debugName = nullptr);
    
    Result Upload(FBlobDeserializer* blobs, FSerializedCurve const& source, GeometryHandle& outHandle);
    
    Result Upload(FBlobDeserializer* blobs, FSerializedTexture const& source, TextureHandle& outTexture,
                  const char* debugName = nullptr, bool pinned = false);
    static constexpr uint32_t kMaterialMipTailExtent = 64;
    // Register an owned, randomly readable material mip chain. Other textures use ordinary upload.
    // Set opaqueAlpha only when the source alpha is known to be one throughout.
    Result UploadMaterialTexture(FBlobDeserializer& blobs, FSerializedTexture const& source,
                                 TextureHandle& handle, const char* name = nullptr, bool opaqueAlpha = false);
    struct TextureStreamingSettings
    {
        uint32_t budgetMiB{1024}, uploadMiB{8}, fixedMip{};
        int detailBias{};
        bool fixed{}, feedback{true}, streamPT{true};

        // A nonnegative override pins the source mip for every path-traced material lookup.
        int PathTracingMip() const { return streamPT && !fixed ? -1 : int(fixedMip); }
    } textureStreaming;
    struct TextureStreamingStats
    {
        size_t resident{}, pending{}, retiring{}, uploaded{};
        uint32_t textures{}, tailsOnly{}, feedbackFrames{}, primaryReports{}, secondaryReports{};
        bool waitingForFixedMip{};
    };
    TextureStreamingStats GetTextureStreamingStats() const;
    // Call between scene frames after submitting all views. False with an empty error means uploads are pending.
    bool BeginTextureFrame(bool requireFixed = false, String* error = nullptr);
    [[nodiscard]] String FixedTextureBudgetError() const;
    [[nodiscard]] bool FixedTextureMipReady() const;
    Result Upload(FTexture const& source, TextureHandle& outTexture, const char* debugName = nullptr,
                  bool pinned = false);
    // Stage a validated CPU asset. EndScene publishes the referenced handles as one paged snapshot.
    Result Upload(FProbeVolume const& source, ProbeVolumeHandle& handle);
    [[nodiscard]] Result Query(ProbeVolumeHandle handle) const;
    void Retire(ProbeVolumeHandle handle);
    [[nodiscard]] RHIBuffer* GetProbeVolumeBuffer() const;
    void UploadProbeAtlas(RHICommandList* cmd);
    [[nodiscard]] RHIBuffer* GetProbeSpatialBuffer() const;
    // Resolve a portable snapshot with the current committed lighting, suitable for static export.
    bool FreezeProbes(FProbeVolume& volume, Span<const GSLight> probeLights = {}) const;
    [[nodiscard]] uint32_t GetProbeVolumeCount() const { return mLastUpdateResult.probeVolumes.count; }
    // Coordinates in the current committed atlas. Reacquire after EndScene, including sky/sun edits.
    struct ProbeAtlasInfo
    {
        uint64_t hash;
        uint32_t row;
        uint3 extent;
    };
    [[nodiscard]] ProbeAtlasInfo GetProbeAtlasInfo() const;
    [[nodiscard]] bool ProbeSunUnavailable() const { return mLastUpdateResult.probeSunUnavailable; }
    [[nodiscard]] bool ProbeSunOutOfRange() const { return mLastUpdateResult.probeSunOutOfRange; }
    [[nodiscard]] uint64_t GetBakeSourceKey() const;

    Result UploadEnvironmentMap(FTexture const& source);
    void SetEnvironmentLighting(TextureHandle marginal, TextureHandle conditional, TextureHandle panorama,
                                TextureHandle specular, FEnvironmentLighting const& lighting, TextureHandle sky = {});
    // Call between frames after submitting the last references and completing uploads for these handles.
    void Retire(Vector<GeometryHandle> geometry, Vector<TextureHandle> textures);
    [[nodiscard]] bool HasEnvironmentMap() const { return mEnvMapIndex.IsValid(); }

    Result Upload(RHIBuffer* dst, Span<const unsigned char> data, uint32_t dstOffset = 0);
    
    [[nodiscard]] Result Query(GeometryHandle handle) const;
    [[nodiscard]] SharedPtr<const FMeshTopology> MeshTopology(GeometryHandle handle) const;
    [[nodiscard]] Result Query(TextureHandle texture) const;

    // One object-space DAG error for all static ray geometry. Zero preserves the original IB and primitive IDs.
    // Drive with Poll/Join between frames. Query returns the published error even while a new cut is in flight.
    [[nodiscard]] Result SetStaticMeshLOD(float error);
    [[nodiscard]] Result QueryStaticMeshLOD(float& outError) const;
    [[nodiscard]] uint64_t StaticMeshLODRevision() const;

    void Join();
    [[nodiscard]] Result Poll(size_t timeout);


    // Returns the published material texture residency revision for accumulation history.
    uint64_t UpdateUBO(RendererUBO& globals) const;

    struct UpdateResult
    {
        GSOffsetCount instances;
        GSMaterialStats materialStats;
        GSGeometryStats geometryStats;
        uint32_t rasterQueueMask{};
        bool rasterAdditive{};
        uint32_t rasterFrontQueues{};
        GSOffsetCount volumes;
        GSOffsetCount reflectionProbes;
        uint64_t reflectionHash{};
        GSOffsetCount probeVolumes;
        uint64_t probeHash{};
        bool hasNormalizedReflections{};
        bool probeSunOutOfRange{}; // At least one field used a projected sun direction.
        bool probeSunUnavailable{}; // Sun transfer requires one valid directional light.
        GSOffsetCount previousPoses;
        GSOffsetCount materials;
        uint64_t rasterMaterialAddress{}; // GSRasterMaterial[materials.count] in the same snapshot.
        GSOffsetCount lights;
        uint32_t rasterMainLight{}; // Validated index in the sorted light table, or zero.
        GSOffsetCount emissiveClusters;
        struct LightBVH
        {
            uint32_t valid{0u};
            uint32_t analyticRoot{UINT32_MAX};
            uint32_t analyticCount{};
            GSOffsetCount nodes;
            GSOffsetCount nodeIndices;
            GSOffsetCount distantNodes;
            GSOffsetCount distantLightIndices;
            GSOffsetCount bitmasks;
            GSOffsetCount lightIndices;
            GSOffsetCount globalLightIndices;
        } lightBVH;
        /* Hashes */
        uint64_t instancesHash{0u};
        uint64_t previousPosesHash{0u};
        uint64_t materialsHash{0u};
        uint64_t volumesHash{0u};
        uint64_t lightsHash{0u};
        uint64_t emissiveClustersHash{0u};
    };

    struct GPUSceneTables
    {        
        Span<GSInstance> instances;
        Span<GSMaterial> materials;
        Span<GSLight> lights;
        Span<GSVolume> volumes;
        Span<GSReflectionProbe> reflectionProbes{}; // Borrowed until EndScene, highest priority first.
        ProbeVolumeHandle probeField{}; // One committed diffuse field, independent of reflection captures.
        Span<const GSLight> probeLights{}; // Optional filtered PRT inputs, including the sky at index zero.
        // When requested, fill one unique, generation-aware ID per instance. UINT64_MAX
        // opts out. Change the ID on a teleport or another break in correspondence.
        Span<uint64_t> instanceMotionIDs;
        // One-based ordinal among submitted directionals. Zero disables Sun Only lighting.
        uint32_t mainDirectional{1};
    };

    // Commit scene/dynamic edits outside render-graph recording. Before replacing a
    // snapshot, submit all command lists that reference it; recycling waits for GPU
    // completion, not for a fixed number of frames. Previous UpdateResult ranges are
    // not valid for new recordings after a subsequent commit replaces them.
    GPUSceneTables BeginScene(uint32_t instanceCount, uint32_t materialCount, uint32_t lightCount,
                              bool trackInstanceMotion = false, uint32_t volumeCount = 0);
    void ResolveGeometry(GeometryHandle handle, uint32_t& outPrimitiveOffset, uint32_t& outPrimitiveType,
                         GSInstanceFlags& outPrimitiveFlags) const;
    UpdateResult EndScene(GPUSceneTables& tables, GPUSceneUpdateFlags flag = kDefaultGPUSceneUpdateFlags);

    // O(1) CPU snapshots from the last EndScene. Before publication or after reset,
    // return InProgress and zero the output, even if assets have already been uploaded.
    [[nodiscard]] Result QuerySceneMaterialStats(GSMaterialStats& outStats) const;
    [[nodiscard]] Result QuerySceneGeometryStats(GSGeometryStats& outStats) const;
    // For selection breakdowns. Uses the same committed indices and lifetime as GetInstance.
    [[nodiscard]] GSPrimitiveCounts GetInstancePrimitiveCounts(uint32_t index) const;

    // Stable addresses used as RHIResourceDesc::userData for scene-owned allocations.
    static constexpr char kTextureAllocationTag[] = "GPUScene Textures";
    static constexpr char kBufferAllocationTag[] = "GPUScene Buffers";
    static constexpr char kRTASAllocationTag[] = "GPUScene RTAS";

    struct MemoryStat
    {
        String name;
        size_t bytes;
    };
    struct PagePoolStat
    {
        String name;
        size_t physicalPages{0}; // Physical buffers; one can cover multiple logical pages
        size_t logicalPages{0};
        size_t leafTables{0}; // Does not include the always-present root table
        size_t logicalPageBytes{0};
        size_t capacityBytes{0}; // Addressable payload bytes, excluding tables and allocator padding
        size_t payloadBytes{0}; // Actual payload allocation size
        size_t pageTableBytes{0}; // Actual root and leaf allocation sizes
        size_t liveBytes{0}; // Active suballocations, including any upload alignment padding
        size_t retiredBytes{0}; // Superseded allocations awaiting reclamation, possibly already GPU-complete
        size_t retiredAllocations{0};
    };
    // Optional page details are captured with the memory breakdown under the same residency lock.
    // This is observational only: it does not poll queues, wait for GPU idle, or reclaim pages.
    void DbgGetMemoryStatistics(Vector<MemoryStat>& outStats, Vector<PagePoolStat>* outPages = nullptr) const;
    [[nodiscard]] String DbgGetBufferStatistics() const;

    enum class TLASBuildResult
    {
        Built,
        Empty
    };
    [[nodiscard]] TLASBuildResult BuildTLAS(RHICommandList* cmd, bool update = false);
    [[nodiscard]] bool HasDynamicGeometry() const;
    [[nodiscard]] bool HasDynamicTextures() const;
    [[nodiscard]] bool HasCurveGeometry() const;

    // Opt-in geometry preserves vertex/leaf identity between rendered poses. Invalidate when
    // replacing or reordering that identity (including teleports). Index writes alone do not imply this.
    void InvalidateGeometryHistory(GeometryHandle handle);
    // Called by the scene update pass before any writes to the live pose in a rendered frame.
    void PrepareGeometryHistory(Vector<HistoryCapture>& captures);
    // Called while recording each view's UBO. A skipped render never advances pose history.
    // Keep lastSample per view so a second view can consume the same scene sample.
    void PrepareViewMotionHistory(RendererUBO& view, uint64_t& lastSample);
    // Stable across reprojectable motion. Changes on instance identity, shading edits or
    // dynamic writes without valid history. Temporal consumers compare it per rendered view.
    enum class HistoryDomain { Surface, Froxel, RasterLighting };
    [[nodiscard]] uint64_t GetReprojectionHistoryKey(HistoryDomain domain = HistoryDomain::Surface) const;
    // Froxel and RasterLighting exclude the primary sun's transform. Track its motion per pass and view.
    [[nodiscard]] float UpdateSunConfidence(float3& previousSun) const;
    [[nodiscard]] uint32_t UpdateSunHistoryLimit(float3& previousSun) const;
    struct HistoryDraw { uint32_t instanceIndex, indexCount; };
    [[nodiscard]] Span<const HistoryDraw> GetGeometryHistoryDraws() const;
    // Rebuild raster graphs when a new post-opaque queue becomes active.
    [[nodiscard]] uint32_t GetRasterQueueMask() const { return mLastUpdateResult.rasterQueueMask; }
    [[nodiscard]] uint64_t GetRasterMaterialAddress() const { return mLastUpdateResult.rasterMaterialAddress; }
    [[nodiscard]] uint32_t GetRasterFrontQueues() const { return mLastUpdateResult.rasterFrontQueues; }
    [[nodiscard]] bool HasRasterAdditive() const { return mLastUpdateResult.rasterAdditive; }

    void BeginDynamicUpdate();
    /**
	 * @brief Host-mapped copy of FP32 positions and packed attributes. Requires isGpu = false.
	 */
    void UpdateDynamicMeshCPU(GeometryHandle handle, Span<const FDynamicVertex> vertices = {},
                              Span<const uint32_t> indices = {});
    /**
     * @brief Device-local FDynamicVertex writes. Requires isGpu = true with @ref Allocate.
     * @note  This in effect only marks the geometry dirty, and is thread-safe to commit.
     */
    void UpdateDynamicMeshGPU(GeometryHandle handle, bool updateVertices, bool updateIndices);
    /**
     * @brief Host-mapped copy. Requires isGpu = false with @ref Allocate.
     */
    void UpdateDynamicCurveCPU(GeometryHandle handle, Span<const FCurveDOTSVertex> vertices = {},
                               Span<const uint32_t> indices = {}, Span<const FCurveLeaf> leaves = {});
    /**
     * @brief Device local writes. Requires isGpu = true with @ref Allocate.
     * @note  This in effect only marks the geometry dirty, and is thread-safe to commit.
     */
    void UpdateDynamicCurveGPU(GeometryHandle handle, bool updateVertices, bool updateIndices, bool updateLeaves);
    /**
     * @brief Host-mapped copy. Requires isGpu = false with @ref Allocate.
     */
    void UpdateDynamicTextureCPU(TextureHandle handle, FTexture const& source);
    /**
     * @brief Device local writes. Requires isGpu = true with @ref Allocate.
     * @note  This in effect only marks the texture dirty, and is thread-safe to commit.
     */
    uint32_t UpdateDynamicTextureGPU(TextureHandle handle,
                                     DynamicTextureGPUAccess access = DynamicTextureGPUAccess::UAV);
    void EndDynamicUpdate();

    /**
     * @brief Commits host-side geometry and texture updates.
     *        GPU-side updates are not required to be committed, as they are already in device-local memory.
     */
    void UploadDynamicGeometryCPU(RHICommandList* cmd);
    void UploadDynamicTexturesCPU(RHICommandList* cmd);
    void BeginDynamicTextureGPU(RHICommandList* cmd, TexturePoolKind pool, DynamicTextureGPUAccess access);
    void EndDynamicTextureGPU(RHICommandList* cmd, TexturePoolKind pool, DynamicTextureGPUAccess access);
    void BeginDynamicTextureGPU(RHICommandList* cmd, bool is3D, DynamicTextureGPUAccess access)
    {
        BeginDynamicTextureGPU(cmd, is3D ? TexturePoolKind::E3D : TexturePoolKind::E2D, access);
    }
    void EndDynamicTextureGPU(RHICommandList* cmd, bool is3D, DynamicTextureGPUAccess access)
    {
        EndDynamicTextureGPU(cmd, is3D ? TexturePoolKind::E3D : TexturePoolKind::E2D, access);
    }
    [[nodiscard]] RHITexture* ResolveDynamicTextureGPU(TextureHandle handle, RHITextureUsage requiredUsage) const;
    void CompleteDynamicTextureGPU(TextureHandle handle, DynamicTextureGPUAccess access);

    void BuildBLAS(RHICommandList* cmd);
    [[nodiscard]] uint32_t GetDynamicRefitCount() const;
    [[nodiscard]] uint32_t GetDynamicRebuildCount() const;

    /**
     * @brief Garbage-collects geometry and textures no longer referenced by the committed
     *        scene tables.
     */
    void Collect();

    [[nodiscard]] GSInstance GetInstance(uint32_t index) const
    {
        CHECK_MSG(index < mCommittedInstances.size(), "GetInstance index {} out of range ({})", index,
                  mCommittedInstances.size());
        return mCommittedInstances[index];
    }
    [[nodiscard]] uint32_t GetInstanceCount() const { return static_cast<uint32_t>(mCommittedInstances.size()); }
    // A filtered bake view already encodes authoring eligibility.
    [[nodiscard]] bool BakeContributor(uint32_t i) const
    {
        auto type = GetInstance(i).type;
        return (type & kGSInstanceTypeMask) == kGSInstanceTypeMesh &&
            (mBakeSource || !(type & to_integer(GSInstanceFlagsBits::Dynamic)));
    }
    [[nodiscard]] uint32_t InstanceFromTLAS(uint32_t tlasID) const
    {
        return tlasID < mCommittedInstances.size() ? tlasID : UINT32_MAX;
    }
    [[nodiscard]] GSLight GetLight(uint32_t index) const
    {
        CHECK_MSG(index < mCommittedLights.size(), "GetLight index {} out of range ({})", index,
                  mCommittedLights.size());
        return mCommittedLights[index];
    }
    [[nodiscard]] uint32_t GetLocalLightCount() const { return mLastUpdateResult.lightBVH.analyticCount; }
    [[nodiscard]] uint32_t GetLightCount() const { return static_cast<uint32_t>(mCommittedLights.size()); }
    [[nodiscard]] GSMaterial GetMaterial(uint32_t index) const
    {
        CHECK_MSG(index < mCommittedMaterials.size(), "GetMaterial index {} out of range ({})", index,
                  mCommittedMaterials.size());
        return mCommittedMaterials[index];
    }
    [[nodiscard]] uint32_t GetMaterialCount() const { return static_cast<uint32_t>(mCommittedMaterials.size()); }

    /* Scene buffers are stable page-table bindings, not contiguous payload buffers.
     * Use IGPUScene.slang helpers for shader access. Staging is a synchronization-only
     * page-table resource; physical copy/build ranges are resolved internally. */
    [[nodiscard]] RHIBuffer* GetPrimitiveBuffer() const;
    [[nodiscard]] RHIBuffer* GetDynamicPrimitiveBuffer() const;
    [[nodiscard]] RHIBuffer* GetDynamicStagingBuffer() const;
    [[nodiscard]] RHIBuffer* GetInstanceBuffer() const;
    [[nodiscard]] RHIBuffer* GetPreviousPoseBuffer() const;
    [[nodiscard]] RHIBuffer* GetMaterialBuffer() const;
    [[nodiscard]] GSVolume GetVolume(uint32_t index) const
    {
        CHECK(index < mCommittedVolumes.size());
        return mCommittedVolumes[index];
    }
    [[nodiscard]] uint32_t GetVolumeCount() const { return static_cast<uint32_t>(mCommittedVolumes.size()); }
    [[nodiscard]] RHIBuffer* GetVolumeBuffer() const;
    [[nodiscard]] RHIBuffer* GetReflectionProbeBuffer() const;
    [[nodiscard]] uint32_t GetReflectionProbeCount() const { return mLastUpdateResult.reflectionProbes.count; }
    [[nodiscard]] bool HasNormalizedReflections() const { return mLastUpdateResult.hasNormalizedReflections; }
    [[nodiscard]] RHIBuffer* GetLightBuffer() const;
    [[nodiscard]] RHIBuffer* GetEmissiveClusterBuffer() const;
    [[nodiscard]] RHIBuffer* GetLightBVHNodeBuffer() const;
    [[nodiscard]] RHIBuffer* GetLightBVHLightIndexBuffer() const;
    [[nodiscard]] RHIBuffer* GetLightBVHBitmaskBuffer() const;
    [[nodiscard]] RHIBuffer* GetLightBVHGlobalIndexBuffer() const;
    [[nodiscard]] RHIBuffer* GetLightBVHNodeIndexBuffer() const;
    [[nodiscard]] bool NeedsLightBVHRefit() const;
    [[nodiscard]] uint32_t GetLightBVHRefitLevelCount() const;
    [[nodiscard]] uint32_t GetLightBVHRefitLevelOffset(uint32_t level) const;
    [[nodiscard]] uint32_t GetLightBVHRefitLevelNodeCount(uint32_t level) const;
    [[nodiscard]] uint32_t GetLightBVHFirstNodeIndex() const;
    [[nodiscard]] GSOffsetCount GetLightBVHNodes() const;
    [[nodiscard]] GSOffsetCount GetLightBVHDistantNodes() const;
    /* Textures */
    [[nodiscard]] BindlessPool* GetTexture2DPool();
    [[nodiscard]] BindlessPool* GetTexture3DPool();
    [[nodiscard]] BindlessPool* GetTextureCubePool();
    [[nodiscard]] BindlessPool const* GetTexture2DPool() const;
    [[nodiscard]] BindlessPool const* GetTexture3DPool() const;
    [[nodiscard]] BindlessPool const* GetTextureCubePool() const;
    [[nodiscard]] RHITexture* GetFoundationDefaultTexture2D() const;
    [[nodiscard]] RHITexture* GetFoundationDefaultTexture2DFloat() const;
    [[nodiscard]] RHIBuffer* GetFoundationDefaultBufferFloat() const { return mFoundationDefaultBufferFloat.Get(); }
    /* AS */
    [[nodiscard]] RHIAccelerationStructure* GetTLAS() const
    {
        return mTLAS.IsValid() ? mTLAS.Get() : nullptr;
    }
    /* Samplers */
    [[nodiscard]] RHIBuffer* GetSobolMatricesBuffer() const { return Assets().mSobolMatricesBuffer.Get(); }

    void Reset();

private:
    struct Details;
    UniquePtr<Details> mImpl;
    GPUScene* mBakeSource{};
    GPUScene& Assets() { return mBakeSource ? *mBakeSource : *this; }
    GPUScene const& Assets() const { return mBakeSource ? *mBakeSource : *this; }
    uint64_t UpdateAssetGlobals(RendererUBO& globals) const;

    UpdateResult mLastUpdateResult;
    // Per-frame commits
    Vector<GSInstance> mCommittedInstances;
    Vector<GSLight> mCommittedLights;
    Vector<GSVolume> mCommittedVolumes;
    Vector<GSReflectionProbe> mCommittedReflectionProbes;
    Vector<GSMaterial> mCommittedMaterials;
    RHIDeviceScopedHandle<RHIAccelerationStructure> mTLAS;
    uint32_t mLastTLASInstancesCount{0};
    // Shared default resources
    RHIDeviceScopedHandle<RHIBuffer> mSobolMatricesBuffer;
    RHIDeviceScopedHandle<RHIBuffer> mFoundationDefaultBufferFloat;

public:
    // Texture Handles
    TextureHandle mFoundationDefaultTexture2DIndex;
    TextureHandle mFoundationDefaultTexture2DFloatIndex;
    TextureHandle mFoundationDefaultTextureCubeIndex;
    // Precomputed LUTs (texture2D pool)
    TextureHandle mLUTGGXEIndex;
    TextureHandle mLUTGGXEavgIndex;
    TextureHandle mLUTGGXEIORavgIndex;
    TextureHandle mLUTGGXEIORInvavgIndex;
    TextureHandle mBlueNoiseIndex;
    // Precomputed LUTs (texture3D pool)
    TextureHandle mLUTGGXEIORIndex;
    TextureHandle mLUTGGXEIORInvIndex;
    TextureHandle mLUTSheenLTCIndex;
    // Environment map (panorama/CDFs in texture2D pool, specular in textureCube pool)
    TextureHandle mEnvMapIndex;
    TextureHandle mEnvMapSkyIndex;
    TextureHandle mEnvMapSpecularIndex;
    float mEnvRadianceScale{1.f}, mEnvSkyAverageRadiance{1.f};
    float3 mEnvAverageColor{1.f};
    TextureHandle mEnvMapMarginalCDFIndex;
    TextureHandle mEnvMapConditionalCDFIndex;
    uint32_t mEnvMapPrefilteredMips{0u};
    Array<float3, 9> mEnvSHCoeffs{};
    float mEnvMapAverageRadiance{1.0f};
};

ENUM_NAME_CONV_BEGIN(GPUScene::Result)
ENUM_NAME(Ready)
ENUM_NAME(InProgress)
ENUM_NAME(InvalidInput)
ENUM_NAME(InvalidHandle)
ENUM_NAME(OutOfMemory)
ENUM_NAME(DecodeFailed)
ENUM_NAME(Cancelled)
ENUM_NAME_CONV_END()
