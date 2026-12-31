#pragma once
#include "../../Core/ShaderInterop.h"
#ifdef __cplusplus
#include "Flags.h"
#include "../../Resource/GeometryData.h"
#include <Math/Math.hpp>
#include <cstdint>
using Foundation::Math::float3;
using Foundation::Math::float4;
using Foundation::Math::quat;
#endif

FND_GPU_CONST uint32_t kGSInstanceTypeMesh = 0u;
FND_GPU_CONST uint32_t kGSInstanceTypeCurve = 1u;
FND_GPU_CONST uint32_t kGSInstanceTypeMask = 0xFFu;
FND_GPU_CONST uint32_t kGSInstanceTransparencyMask =
    uint32_t(GSInstanceFlagsBits::Alpha) | uint32_t(GSInstanceFlagsBits::Transmissive);
FND_GPU_CONST uint32_t kLightSelectionClusterBit = 1u << 31u;
FND_GPU_CONST uint32_t kLightSelectionIndexMask = ~kLightSelectionClusterBit;
FND_GPU_CONST uint32_t kProbeVisibilityWords = 5u; // Eight baked masks plus 12 recovery bits per octant.

FND_GPU_PUBLIC struct GSOffsetCount
{
    FND_GPU_PUBLIC uint32_t offset FND_GPU_DEFAULT(0u);
    FND_GPU_PUBLIC uint32_t count FND_GPU_DEFAULT(0u);
};

#ifdef __cplusplus
#pragma pack(push, 1)
#endif
// The three rows map world positions into the unit box [-1,1].
FND_GPU_PUBLIC struct GSReflectionProbe
{
    FND_GPU_PUBLIC float4 worldToBox[3];
    FND_GPU_PUBLIC float3 captureOrigin;
    FND_GPU_PUBLIC float blendDistance;
    FND_GPU_PUBLIC uint32_t texture, mipCount;
    FND_GPU_PUBLIC float maximumGain; // Zero disables APV normalization.
    FND_GPU_PUBLIC float referenceSH[9]; // Cosine-convolved luminance divided by pi.
};

FND_GPU_PUBLIC struct GSProbeVolume
{
    FND_GPU_PUBLIC float3 origin; // World position of the lower grid corner.
    FND_GPU_PUBLIC float3 extent; // Metres along each grid axis.
    FND_GPU_PUBLIC uint32_t nx, ny, nz;
    FND_GPU_PUBLIC GSOffsetCount probes; // Probe index to atlas texel, used by the editor.
    FND_GPU_PUBLIC uint32_t atlasWidth; // Square XY slice, in tiles.
    FND_GPU_PUBLIC float3 atlasInvExtent;
    FND_GPU_PUBLIC uint32_t atlasTextures[7]; // RGB9E5 L0 followed by six RGBA16F planes.
    FND_GPU_PUBLIC uint32_t children;
    FND_GPU_PUBLIC uint32_t cells, bricks; // Absolute word offsets, ~0u for a uniform field.
    FND_GPU_PUBLIC uint32_t brickNeighbors; // One word per brick, missing neighbors in a 3^3 stencil.
    FND_GPU_PUBLIC uint32_t visibility; // kProbeVisibilityWords per cell, ~0u if absent.
    FND_GPU_PUBLIC uint32_t validityBits; // Probe bits with octants, otherwise a byte per cell. ~0u for uniform.
    FND_GPU_PUBLIC uint32_t partitionLUT; // 256 binary masks followed by 16 mixed-mask partitions.
    FND_GPU_PUBLIC uint32_t cellPartitions; // Four bits per cell, ~0u without octants.
    FND_GPU_PUBLIC uint32_t skyTextures[3]; // FP16 planes (4 + 4 + 1), ~0u without PRT.
    FND_GPU_PUBLIC float3 axes[3]; // Grid-to-world columns.
    FND_GPU_PUBLIC float4 dual[3]; // World-to-grid rows, with perpendicular face distance per metre in w.
    FND_GPU_PUBLIC uint32_t samplePositions FND_GPU_DEFAULT(~0u); // Three FP32 words per probe, ~0u for lattice positions.
    FND_GPU_PUBLIC uint32_t sharedFaces FND_GPU_DEFAULT(~0u); // Sparse changes to the cell octant masks.
    FND_GPU_PUBLIC uint32_t sparseTiles; // Open-addressed uint4(X,Y,Z,tile) table.
    FND_GPU_PUBLIC uint32_t sparseMask, tileCells, coarseBricks, tilePhase;
    FND_GPU_PUBLIC uint32_t baseCells, baseTiles;
};

// Dense live instance order. Only receivers have an alternate raster geometry offset.
FND_GPU_PUBLIC struct GSLightmapBinding
{
    FND_GPU_PUBLIC float4 scaleOffset;
    FND_GPU_PUBLIC uint32_t primitiveOffset;
};

FND_GPU_PUBLIC struct GSMesh
{
    FND_GPU_PUBLIC FPositionFrame frame; // Static BLAS transformData. Unused on dynamic meshes.
    FND_GPU_PUBLIC GSOffsetCount vertices; // Absolute byte offset + count in primitive pages (static FQVertex or dynamic FDynamicVertex).
    FND_GPU_PUBLIC GSOffsetCount indices; // Current BLAS triangle order for static meshes, original IB at zero error.
    FND_GPU_PUBLIC GSOffsetCount groups; // FLODGroup
    FND_GPU_PUBLIC GSOffsetCount meshlets; // FMeshlet
    FND_GPU_PUBLIC uint32_t meshletVtxOffset;
    FND_GPU_PUBLIC uint32_t meshletTriOffset;
    FND_GPU_PUBLIC uint32_t meshletGlobalIndex;
    FND_GPU_PUBLIC GSOffsetCount emissiveMeshlets;
    FND_GPU_PUBLIC GSOffsetCount emissiveAliases;
    FND_GPU_PUBLIC GSOffsetCount emissivePrimitiveMap;
    FND_GPU_PUBLIC uint32_t historyOffset FND_GPU_DEFAULT(UINT32_MAX);
    FND_GPU_PUBLIC uint32_t uv1Offset FND_GPU_DEFAULT(UINT32_MAX); // Optional UNORM16x2 per vertex.
};

FND_GPU_PUBLIC enum class RasterQueue : uint32_t
{
    Opaque,
    Transparency,
    Transmission,
    Count
};

#ifdef __cplusplus
inline constexpr
#else
public
#endif
uint32_t RasterQueueBit(RasterQueue queue)
{
    return 1u << uint32_t(queue);
}
FND_GPU_CONST uint32_t kAllRasterQueues = (1u << uint32_t(RasterQueue::Count)) - 1u;

FND_GPU_PUBLIC struct GSInstance
{
    // T * R * S in glTF order.
    FND_GPU_PUBLIC float3 transform FND_GPU_DEFAULT(0);
    FND_GPU_PUBLIC quat rotation FND_GPU_DEFAULT(quat(0, 0, 0, 1));
    FND_GPU_PUBLIC float3 scale FND_GPU_DEFAULT(1);
    FND_GPU_PUBLIC uint32_t resourceOffset FND_GPU_DEFAULT(UINT32_MAX); // Virtual mesh/curve header byte offset.
    FND_GPU_PUBLIC uint32_t materialIndex FND_GPU_DEFAULT(0u);
    FND_GPU_PUBLIC uint32_t resourceIndex FND_GPU_DEFAULT(UINT32_MAX); // CPU-side geometry index for diagnostics.
    // Geometry kind in the low byte. EndScene derives Alpha and Transmissive independently, or Opaque if neither.
    FND_GPU_PUBLIC uint32_t type FND_GPU_DEFAULT(kGSInstanceTypeMesh);
    FND_GPU_PUBLIC uint32_t emissiveClusterOffset FND_GPU_DEFAULT(UINT32_MAX);
    FND_GPU_PUBLIC RasterQueue rasterQueue FND_GPU_DEFAULT(RasterQueue::Opaque);
    FND_GPU_PUBLIC uint64_t sortID FND_GPU_DEFAULT(0u);
};

FND_GPU_PUBLIC struct GSInstancePose
{
    FND_GPU_PUBLIC float3 transform FND_GPU_DEFAULT();
    FND_GPU_PUBLIC quat rotation FND_GPU_DEFAULT(quat(0, 0, 0, 1));
    FND_GPU_PUBLIC float3 scale FND_GPU_DEFAULT(1);
    FND_GPU_PUBLIC GSInstanceMotionState state FND_GPU_DEFAULT();
};

FND_GPU_PUBLIC struct GSEmissiveCluster
{
    FND_GPU_PUBLIC uint32_t instanceIndex;
    FND_GPU_PUBLIC uint32_t meshletIndex;
    FND_GPU_PUBLIC uint32_t aliasOffset;
    FND_GPU_PUBLIC uint32_t triCount;
    FND_GPU_PUBLIC float flux;
    FND_GPU_PUBLIC float3 origin;
    FND_GPU_PUBLIC float3 extent;
};

FND_GPU_PUBLIC struct GSCurveSet
{
    FND_GPU_PUBLIC GSOffsetCount vertices; // FCurveDOTSVertex
    FND_GPU_PUBLIC GSOffsetCount indices; // uint32_t, 12 indices per leaf
    FND_GPU_PUBLIC GSOffsetCount leaves; // FCurveLeaf
    FND_GPU_PUBLIC uint32_t historyOffset FND_GPU_DEFAULT(UINT32_MAX);
    FND_GPU_PUBLIC float3 boundsCenter FND_GPU_DEFAULT(0);
    FND_GPU_PUBLIC float3 boundsExtent FND_GPU_DEFAULT(0);
};
#ifdef __cplusplus
#pragma pack(pop)
#endif

// Push constants for the pre-update snapshot of one tracked allocation.
FND_GPU_PUBLIC struct GSHistoryCapture
{
    FND_GPU_PUBLIC uint32_t vertices, vertexCount, vertexStride;
    FND_GPU_PUBLIC uint32_t leaves, leafCount;
    FND_GPU_PUBLIC uint32_t destination;
    FND_GPU_PUBLIC GSGeometryHistoryState state;
};

FND_GPU_PUBLIC struct LightBVHRefitPush
{
    FND_GPU_PUBLIC uint32_t firstNodeOffset;
    FND_GPU_PUBLIC uint32_t nodeCount;
};

#ifdef __cplusplus
static_assert(sizeof(LightBVHRefitPush) == 8);
static_assert(sizeof(GSOffsetCount) == 8);
static_assert(sizeof(GSLightmapBinding) == 20);
static_assert(sizeof(FPositionFrame) == 48 && offsetof(GSMesh, frame) == 0);
static_assert(sizeof(GSMesh) == 124);
static_assert(sizeof(GSInstance) == 72);
static_assert(sizeof(GSInstancePose) == 44);
static_assert(sizeof(GSEmissiveCluster) == 44);
static_assert(sizeof(GSCurveSet) == 52);
static_assert(sizeof(GSHistoryCapture) == 28);
#endif
