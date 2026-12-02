#pragma once
#include <Core/Allocator.hpp>
#include <Core/AllocatorStack.hpp>
#include <Core/JobSystem.hpp>
#include <Core/Logging.hpp>
#include <RenderCore/Bindless.hpp>
#include <RenderCore/ImmediateContext.hpp>
#include <cstddef>
#include "Curve.hpp"
#include "Mesh.hpp"
#include "Precompute.hpp"
#include "Shaders/Flags.h"
#include "Shaders/FogVolume.h"
#include "Texture.hpp"

using namespace Math;
using namespace RenderCore;
struct RendererUBO;

// Must match the procedural hit-group bindings in Render/Pathtracer.cpp.
inline constexpr uint32_t kRectLightSBTOffset = 3u;
inline constexpr uint32_t kDiskLightSBTOffset = 4u;
inline constexpr uint32_t kCurveSBTOffset = 5u;
inline constexpr uint32_t kSphereLightSBTOffset = 6u;
inline constexpr uint32_t kGSInstanceTypeMesh = 0u;
inline constexpr uint32_t kGSInstanceTypeCurve = 1u;
inline constexpr uint32_t kGSInstanceTypeMask = 0xFFu;
// Light Flags
inline constexpr uint32_t kGSLightTypeMask = 0xFFu;
inline constexpr uint32_t kGSLightTypeEnvironment = 0u;
inline constexpr uint32_t kGSLightTypeDirectional = 1u;
inline constexpr uint32_t kGSLightTypePoint = 2u;
inline constexpr uint32_t kGSLightTypeSpot = 3u;
inline constexpr uint32_t kGSLightTypeDisk = 4u;
inline constexpr uint32_t kGSLightTypeRect = 5u;
inline constexpr uint32_t kLightSelectionClusterBit = 1u << 31u;
inline constexpr uint32_t kLightSelectionIndexMask = ~kLightSelectionClusterBit;

struct GSOffsetCount
{
    uint32_t offset{0u};
    uint32_t count{0u};
};
static_assert(sizeof(GSOffsetCount) == 8);

struct GeometryHandle
{
    uint32_t index{~0u};
    uint32_t version{0};
    [[nodiscard]] bool IsValid() const { return index != ~0u; }
};

struct TextureHandle
{
    uint32_t index{~0u};
    uint32_t version{0};
    bool is3D{false};
    [[nodiscard]] bool IsValid() const { return index != ~0u; }
};

BITMASK_ENUM_BEGIN(GSData, uint8_t)
Mesh = 1 << 0 
BITMASK_ENUM_END()

#pragma pack(push, 1)
struct GSMesh
{
    GSOffsetCount vertices; // absolute byte offset + count in Primitive buffer (@ref FVertex / FQVertex)
    GSOffsetCount indices;  // LOD0 UINT32 indices
    GSOffsetCount groups;   // DAG LOD Group @ref FLODGroup
    GSOffsetCount meshlets; // DAG Meshlets @ref FMeshlet
    uint32_t meshletVtxOffset;
    uint32_t meshletTriOffset;
    uint32_t meshletGlobalIndex;
    GSOffsetCount emissiveMeshlets;
    GSOffsetCount emissiveAliases;
    GSOffsetCount emissivePrimitiveMap;
    float3 boundsCenter;
    float3 boundsExtent;
    uint32_t historyOffset{UINT32_MAX};
};
struct GSInstance
{
    // T * R * S in GLTF order...
    float3 transform{0, 0, 0};
    quat rotation{0, 0, 0, 1};
    float3 scale{1, 1, 1};
    uint32_t resourceOffset{UINT32_MAX}; // Mesh or curve set offset in Primitive buffer (bytes)
    uint32_t materialIndex{0u}; // In Material buffer (offset)
    uint32_t resourceIndex{UINT32_MAX}; // CPU side resource index, see @ref Geometry
    // Set Opaque at scene submission for known full alpha coverage. EndScene clears it for glass.
    uint32_t type{kGSInstanceTypeMesh};
    uint32_t emissiveClusterOffset{UINT32_MAX};
};
// Scalar layout shared with the motion-vector shaders.
struct GSInstancePose
{
    float3 transform{};
    quat rotation{0, 0, 0, 1};
    float3 scale{1};
    GSInstanceMotionState state{};
};
static_assert(sizeof(GSInstancePose) == 44);
// XXX: Uber. Super, even. Surely this works for all our needs...
struct GSMaterial
{
    uint32_t baseColorTexture = UINT32_MAX;
    uint32_t emissiveTexture = UINT32_MAX;
    uint32_t metallicRoughnessTexture = UINT32_MAX;
    uint32_t normalTexture = UINT32_MAX;
    float normalScale = 1.0f;
    uint32_t transmissionTexture = UINT32_MAX;
    uint32_t specularTexture = UINT32_MAX;
    uint32_t specularColorTexture = UINT32_MAX;
    uint32_t anisotropyTexture = UINT32_MAX;
    uint32_t sheenColorTexture = UINT32_MAX;
    uint32_t sheenRoughnessTexture = UINT32_MAX;
    uint32_t clearcoatTexture = UINT32_MAX;
    uint32_t clearcoatRoughnessTexture = UINT32_MAX;
    float4 baseColorFactor;
    float3 emissiveFactor;
    float metallicFactor;
    float roughnessFactor;
    float transmissionFactor;
    float ior;
    float specularFactor;
    float3 specularColorFactor;
    float anisotropyStrength;
    float anisotropyRotation;
    float3 sheenColorFactor;
    float sheenRoughnessFactor;
    float clearcoatFactor;
    float clearcoatRoughnessFactor;
    float subsurfaceFactor;
    float subsurfaceScale = 0.05f;
    float3 subsurfaceColor{1.0f};
    float3 subsurfaceRadius{1.0f, 0.2f, 0.1f};
    uint32_t shaderBlockID;
    float hairBetaM = 0.25f;
    float hairBetaN = 0.5f;
    float hairAlpha = 2.0f; // Cuticle tilt in degrees.
};
struct GSLight
{
    uint32_t flags; // type in low byte; see GSLightFlagsBits
    float3 color; // Normalized RGB color
    float power; // Radiant power (type-dependent unit)
    float3 position;
    float3 direction;
    // Directional: x=angularDiameter. Point: x=radius. Spot: x=radius, y=innerCos, z=outerCos. w is unused.
    // Disk: xy=radius. Environment: x=azimuthOffset, y=averageRadiance, 0 when solid color
    float4 params;
    float3 dpdu; // tangent u-axis (Rect: half-extent u)
    float3 dpdv; // tangent v-axis (Rect: half-extent v)
};
struct GSEmissiveCluster
{
    uint32_t instanceIndex;
    uint32_t meshletIndex;
    uint32_t aliasOffset;
    uint32_t triCount;
    float flux;
    float3 origin;
    float3 extent;
};
struct GSCurveSet
{
    GSOffsetCount vertices; // FCurveDOTSVertex
    GSOffsetCount indices;  // uint32_t, 12 indices per leaf
    GSOffsetCount leaves;   // FCurveLeaf
    uint32_t historyOffset{UINT32_MAX};
};
#pragma pack(pop)
static_assert(sizeof(GSMesh) == 96);
static_assert(sizeof(GSInstance) == 60);
static_assert(sizeof(GSMaterial) == 192);
static_assert(sizeof(GSLight) == 84);
static_assert(sizeof(GSEmissiveCluster) == 44);
static_assert(sizeof(GSCurveSet) == 28);
static_assert(sizeof(FCurveDOTSVertex) == 8);
static_assert(sizeof(FCurveLeaf) == 40);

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

class GPUScene
{
public:
    enum class GeometryHistory { None, KeepPositionHistory };

    // GPU push constants for the pre-update snapshot of one tracked allocation.
    struct HistoryCapture
    {
        uint32_t vertices, vertexCount, vertexStride;
        uint32_t leaves, leafCount;
        uint32_t destination;
        GSGeometryHistoryState state;
    };

    static_assert(sizeof(HistoryCapture) == 28);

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
    ~GPUScene();

    Result Upload(FBlobDeserializer* blobs, FSerializedMesh const& source, GeometryHandle& outHandle);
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
    Result Upload(FTexture const& source, TextureHandle& outTexture, const char* debugName = nullptr,
                  bool pinned = false);
    Result UploadEnvironmentMap(FTexture const& source);
    [[nodiscard]] bool HasEnvironmentMap() const { return mEnvMapIndex.IsValid(); }

    Result Upload(RHIBuffer* dst, Span<const unsigned char> data, uint32_t dstOffset = 0);
    
    [[nodiscard]] Result Query(GeometryHandle handle) const;
    [[nodiscard]] Result Query(TextureHandle texture) const;

    void Join();
    [[nodiscard]] Result Poll(size_t timeout);


    void UpdateUBO(RendererUBO& globals) const;

    struct UpdateResult
    {
        GSOffsetCount instances;
        GSOffsetCount volumes;
        GSOffsetCount previousPoses;
        GSOffsetCount materials;
        GSOffsetCount lights;
        GSOffsetCount emissiveClusters;
        struct LightBVH
        {
            uint32_t valid{0u};
            GSOffsetCount nodes;
            GSOffsetCount nodeIndices;
            GSOffsetCount distantNodes;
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
        // When requested, fill one unique, generation-aware ID per instance. UINT64_MAX
        // opts out. Change the ID on a teleport or another break in correspondence.
        Span<uint64_t> instanceMotionIDs;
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
    [[nodiscard]] uint64_t GetReprojectionHistoryKey() const;
    struct HistoryDraw { uint32_t instanceIndex, indexCount; };
    [[nodiscard]] Span<const HistoryDraw> GetGeometryHistoryDraws() const;

    void BeginDynamicUpdate();
    /**
	 * @brief Host-mapped copy. Requires isGpu = false with @ref Allocate.
	 */
    void UpdateDynamicMeshCPU(GeometryHandle handle, Span<const FQVertex> vertices = {},
                              Span<const uint32_t> indices = {});
    /**
     * @brief Device local writes. Requires isGpu = true with @ref Allocate.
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
    void BeginDynamicTextureGPU(RHICommandList* cmd, bool is3D, DynamicTextureGPUAccess access);
    void EndDynamicTextureGPU(RHICommandList* cmd, bool is3D, DynamicTextureGPUAccess access);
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
    [[nodiscard]] BindlessPool const* GetTexture2DPool() const;
    [[nodiscard]] BindlessPool const* GetTexture3DPool() const;
    [[nodiscard]] RHITexture* GetFoundationDefaultTexture2D() const;
    [[nodiscard]] RHITexture* GetFoundationDefaultTexture2DFloat() const;
    [[nodiscard]] RHIBuffer* GetFoundationDefaultBufferFloat() const { return mFoundationDefaultBufferFloat.Get(); }
    /* AS */
    [[nodiscard]] RHIAccelerationStructure* GetTLAS() const
    {
        return mTLAS.IsValid() ? mTLAS.Get() : nullptr;
    }
    /* Samplers */
    [[nodiscard]] RHIBuffer* GetSobolMatricesBuffer() const { return mSobolMatricesBuffer.Get(); }

    void Reset();

private:
    struct Details;
    UniquePtr<Details> mImpl;

    UpdateResult mLastUpdateResult;
    // Per-frame commits
    Vector<GSInstance> mCommittedInstances;
    Vector<GSLight> mCommittedLights;
    Vector<GSVolume> mCommittedVolumes;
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
    // Precomputed LUTs (texture2D pool)
    TextureHandle mLUTGGXEIndex;
    TextureHandle mLUTGGXEavgIndex;
    TextureHandle mLUTGGXEIORavgIndex;
    TextureHandle mLUTGGXEIORInvavgIndex;
    // Precomputed LUTs (texture3D pool)
    TextureHandle mLUTGGXEIORIndex;
    TextureHandle mLUTGGXEIORInvIndex;
    TextureHandle mLUTSheenLTCIndex;
    // Environment map (texture2D pool)
    TextureHandle mEnvMapIndex;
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
