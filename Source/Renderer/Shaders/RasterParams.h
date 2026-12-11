#pragma once
#include "../../Core/ShaderInterop.h"
#ifdef __cplusplus
#include <cstdint>
#pragma pack(push, 1)
#endif

// Indirect draw and mesh-task dispatch records are also consumed by Vulkan.
FND_GPU_PUBLIC struct MeshletTaskDispatch // VkDrawMeshTasksIndirectCommandEXT
{
    FND_GPU_PUBLIC uint32_t groupCountX, groupCountY, groupCountZ;
};
FND_GPU_PUBLIC struct DrawIndirectCommand // VkDrawIndirectCommand
{
    FND_GPU_PUBLIC uint32_t vertexCount, instanceCount, firstVertex, firstInstance;
};
FND_GPU_PUBLIC struct MeshletTaskWork
{
    FND_GPU_PUBLIC uint32_t instanceID; // Absolute instance index.
    FND_GPU_PUBLIC uint32_t firstMeshlet;
    FND_GPU_PUBLIC uint32_t numMeshlets;
};
#ifdef __cplusplus
#pragma pack(pop)
#endif

FND_GPU_CONST uint32_t kScreenHiZMipLevels = 7; // Full resolution plus the six SPD reductions.
FND_GPU_CONST uint32_t kRasterResolveCombined = 0;
FND_GPU_CONST uint32_t kRasterResolveIndirect = 1;
FND_GPU_CONST uint32_t kRasterResolveMerge = 2;
FND_GPU_CONST uint32_t kRasterResolveUpsampleDirect = 3;
FND_GPU_CONST uint32_t kReflectionIrradiance = ~0u; // Evaluate the receiver field along the mirror direction.
FND_GPU_CONST uint32_t kProbeAOFull = 0;
FND_GPU_CONST uint32_t kProbeAOHalf = 1;
FND_GPU_CONST uint32_t kProbeAONeutral = 2;
FND_GPU_CONST uint32_t kProbeReducedGather = 3; // Sample the reduced grid. Apply AO during reconstruction.

FND_GPU_PUBLIC struct GTAOPushConstants
{
    FND_GPU_PUBLIC float radiusPixels, radiusWorld, intensity, bias;
    FND_GPU_PUBLIC uint32_t directionCount, stepCount;
};
FND_GPU_PUBLIC struct TAAPushConstants
{
    FND_GPU_PUBLIC float historyWeight;
    FND_GPU_PUBLIC uint32_t historyValid, neighborhoodClamp, padding;
};
FND_GPU_PUBLIC struct RasterDiffuseSettings
{
    FND_GPU_PUBLIC uint32_t samples;
    FND_GPU_PUBLIC float maxDistance, originBias, depthTolerance, screenFade, strength;
};
FND_GPU_PUBLIC struct RasterScreenSettings
{
    FND_GPU_PUBLIC uint32_t diffuseEnabled, specularEnabled, directEnabled, baseIsEmissive;
    FND_GPU_PUBLIC float specularStrength;
    FND_GPU_PUBLIC float maxRoughness, maxDistance, originBias, depthTolerance, screenFade;
    FND_GPU_PUBLIC RasterDiffuseSettings diffuse;
};
#ifdef __cplusplus
static_assert(sizeof(MeshletTaskDispatch) == 12);
static_assert(sizeof(DrawIndirectCommand) == 16);
static_assert(sizeof(MeshletTaskWork) == 12);
static_assert(sizeof(GTAOPushConstants) == 24);
static_assert(sizeof(TAAPushConstants) == 16);
static_assert(sizeof(RasterDiffuseSettings) == 24);
static_assert(sizeof(RasterScreenSettings) == 64);
#endif
