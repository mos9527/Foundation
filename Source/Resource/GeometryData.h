#pragma once
#include "../Core/ShaderInterop.h"
#ifdef __cplusplus
#include <Math/Math.hpp>
#include <cstdint>
using Foundation::Math::float2;
using Foundation::Math::float3;
using Foundation::Math::float4;
#pragma pack(push, 4)
#endif

FND_GPU_PUBLIC struct FVertex
{
    FND_GPU_PUBLIC float3 position;
    FND_GPU_PUBLIC float3 normal;
    FND_GPU_PUBLIC float3 tangent;
    FND_GPU_PUBLIC float bitangentSign;
    FND_GPU_PUBLIC float2 uv;
};
#ifdef __cplusplus
#pragma pack(pop)
#endif

FND_GPU_PUBLIC struct FLODGroup // @ref clodGroup
{
    FND_GPU_PUBLIC int depth; // DAG level at which the group was generated.
    FND_GPU_PUBLIC float3 center; // Sphere in mesh coordinates.
    FND_GPU_PUBLIC float radius;
    FND_GPU_PUBLIC float error; // Combined simplification error; FLT_MAX for terminal groups.
};

FND_GPU_PUBLIC struct FMeshlet // @ref meshopt_Meshlet
{
    FND_GPU_PUBLIC uint32_t group; // Owning FLODGroup.
    FND_GPU_PUBLIC uint32_t refined; // Group that produced this meshlet; ~0u for original geometry.
    FND_GPU_PUBLIC uint32_t vtxOffset; // In vertices.
    FND_GPU_PUBLIC uint32_t triOffset; // In indices (three per triangle).
    FND_GPU_PUBLIC uint32_t vtxCount;
    FND_GPU_PUBLIC uint32_t triCount;
    FND_GPU_PUBLIC float4 centerRadius;
    FND_GPU_PUBLIC float4 coneAxisAngle; // xyz axis, w = cos(half solid angle).
    FND_GPU_PUBLIC float3 coneApex;
};

FND_GPU_PUBLIC struct FEmissiveMeshlet
{
    FND_GPU_PUBLIC uint32_t meshletIndex;
    FND_GPU_PUBLIC uint32_t aliasOffset;
    FND_GPU_PUBLIC uint32_t triCount;
    FND_GPU_PUBLIC float area;
    FND_GPU_PUBLIC float3 center;
    FND_GPU_PUBLIC float radius;
};

// https://www.pbr-book.org/4ed/Sampling_Algorithms/The_Alias_Method#AliasTable
FND_GPU_PUBLIC struct GSAlias
{
    FND_GPU_PUBLIC float prob;
    FND_GPU_PUBLIC float select;
    FND_GPU_PUBLIC uint32_t alias;
};

#ifdef __cplusplus
#pragma pack(push, 1)
#endif
// Tapered capsule leaf reconstructed at shading time (primitiveIndex / 4).
FND_GPU_PUBLIC struct FCurveLeaf
{
    FND_GPU_PUBLIC float3 p0;
    FND_GPU_PUBLIC float r0;
    FND_GPU_PUBLIC float3 p1;
    FND_GPU_PUBLIC float r1;
    FND_GPU_PUBLIC float u0;
    FND_GPU_PUBLIC float u1;
};
#ifdef __cplusplus
#pragma pack(pop)
static_assert(sizeof(FVertex) == 48);
static_assert(sizeof(FLODGroup) == 24);
static_assert(sizeof(FMeshlet) == 68);
static_assert(sizeof(FEmissiveMeshlet) == 32);
static_assert(sizeof(GSAlias) == 12);
static_assert(sizeof(FCurveLeaf) == 40);
#endif
