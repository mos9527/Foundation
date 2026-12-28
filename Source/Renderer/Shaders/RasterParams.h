#pragma once
#include "../../Core/ShaderInterop.h"
#ifdef __cplusplus
#include <cstdint>
#pragma pack(push, 1)
#endif

// A partial final task can cost one extra workgroup per instance.
FND_GPU_CONST uint32_t kMeshWorkGroupSize = 64;
FND_GPU_CONST uint32_t kMaxInstanceCount = 65536;
FND_GPU_CONST uint32_t kMaxMeshletCount = 1000000;
FND_GPU_CONST uint32_t kMaxMeshletTaskWorkCount = kMaxMeshletCount / kMeshWorkGroupSize + kMaxInstanceCount;
// VBuffer: one-based triangle in the append-only task table, back face, two reactive bits.
FND_GPU_CONST uint32_t kVisibilityBackFace = 1u << 29;
FND_GPU_CONST uint32_t kVisibilityReactiveShift = 30;
FND_GPU_CONST uint32_t kQueueOrderTile = 256;
FND_GPU_CONST uint32_t kOITDepthBins = 512;

// Indirect draw and mesh-task dispatch records are also consumed by Vulkan.
FND_GPU_PUBLIC struct MeshletTaskDispatch // VkDrawMeshTasksIndirectCommandEXT
{
    FND_GPU_PUBLIC uint32_t groupCountX, groupCountY, groupCountZ;
};
FND_GPU_PUBLIC struct MeshletTaskWork
{
    FND_GPU_PUBLIC uint32_t instanceID; // Absolute instance index.
    FND_GPU_PUBLIC uint32_t firstMeshlet;
    FND_GPU_PUBLIC uint32_t numMeshlets;
};

FND_GPU_PUBLIC struct RasterQueueItem
{
    FND_GPU_PUBLIC uint32_t instanceID, firstTask, taskCount;
    FND_GPU_PUBLIC float depth;
    FND_GPU_PUBLIC uint32_t idHi, idLo;
    FND_GPU_PUBLIC uint32_t offset, count; // Visible meshlets within this sorted tile.
};

FND_GPU_PUBLIC struct RasterQueueCull
{
    FND_GPU_PUBLIC uint32_t queueIndex;
    FND_GPU_PUBLIC float adaptiveRange;
};
#ifdef __cplusplus
#pragma pack(pop)
#endif

FND_GPU_CONST uint32_t kScreenHiZMipLevels = 7; // Full resolution plus the six SPD reductions.
// The raw path packs direct into screen lighting. Native publishes receiver radiance separately.
FND_GPU_CONST uint32_t kRasterDirectRaw = 1;
FND_GPU_CONST uint32_t kRasterDirectNative = 2;
FND_GPU_CONST uint32_t kRasterResolveCombined = 0;
FND_GPU_CONST uint32_t kRasterResolveIndirect = 1;
FND_GPU_CONST uint32_t kRasterResolveMerge = 2;
FND_GPU_CONST uint32_t kRasterResolveUpsampleDirect = 3;
FND_GPU_CONST uint32_t kRasterUpsampleBilateral = 0;
FND_GPU_CONST uint32_t kRasterUpsampleDirectBilateral = 1;
FND_GPU_CONST uint32_t kRasterUpsampleBilinear = 2;
FND_GPU_CONST uint32_t kProbeAOFull = 0;
FND_GPU_CONST uint32_t kProbeAOHalf = 1;
FND_GPU_CONST uint32_t kProbeAONeutral = 2;
// A single Vulkan specialization constant controls the APV lighting variant.
FND_GPU_CONST uint32_t kProbeAOMask = 3;
FND_GPU_CONST uint32_t kProbeNormalize = 1u << 2;
FND_GPU_CONST uint32_t kProbeSkyOcclusion = 1u << 3;
FND_GPU_CONST uint32_t kProbeDeferredDirect = 1u << 4;
FND_GPU_CONST uint32_t kProbeScreenDiffuse = 1u << 5;
FND_GPU_CONST uint32_t kProbeScreenSpecular = 1u << 6;

FND_GPU_PUBLIC struct GTAOPushConstants
{
    FND_GPU_PUBLIC float radiusPixels, radiusWorld, intensity, bias;
    FND_GPU_PUBLIC uint32_t directionCount, stepCount;
};
FND_GPU_PUBLIC struct TAAPushConstants
{
    FND_GPU_PUBLIC float historyWeight;
    FND_GPU_PUBLIC uint32_t neighborhoodClamp, frameIndex, packedHDR;
};
FND_GPU_PUBLIC struct RasterDiffuseSettings
{
    FND_GPU_PUBLIC uint32_t samples;
    FND_GPU_PUBLIC float maxDistance, originBias, depthTolerance, screenFade, strength;
};
FND_GPU_PUBLIC struct RasterDirectSettings
{
    FND_GPU_PUBLIC uint32_t width, height, streams, bypassScale;
    FND_GPU_PUBLIC uint32_t history, spatial, confidence, channel;
};
FND_GPU_PUBLIC struct RasterScreenSettings
{
    FND_GPU_PUBLIC uint32_t diffuseEnabled, specularEnabled, directMode, baseIsEmissive;
    FND_GPU_PUBLIC float specularStrength;
    FND_GPU_PUBLIC float maxRoughness, maxDistance, originBias, depthTolerance, screenFade;
    FND_GPU_PUBLIC RasterDiffuseSettings diffuse;
};
#ifdef __cplusplus
static_assert(sizeof(MeshletTaskDispatch) == 12);
static_assert(sizeof(MeshletTaskWork) == 12);
static_assert(sizeof(RasterQueueItem) == 32);
static_assert(sizeof(RasterQueueCull) == 8);
static_assert(sizeof(GTAOPushConstants) == 24);
static_assert(sizeof(TAAPushConstants) == 16);
static_assert(sizeof(RasterDiffuseSettings) == 24);
static_assert(sizeof(RasterDirectSettings) == 32);
static_assert(sizeof(RasterScreenSettings) == 64);
#endif
