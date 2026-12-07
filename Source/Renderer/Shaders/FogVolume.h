#pragma once
#ifdef __cplusplus
#include <Math/Math.hpp>
#include <cstdint>
using Foundation::Math::float3;
using Foundation::Math::float4;

// Local box enclosing a scalar GPUScene 3D texture (red channel, mip zero).
struct GSVolume
{
    float3 boundsMin = float3(0);
    float densityScale = 1;
    float3 boundsMax = float3(0);
    float maxDensity = 1; // Conservative bound for both frames, including dynamic writes.
    float3 albedo = float3(1);
    float anisotropy = 0;
    uint32_t densityTexture = ~0u;
    uint32_t nextDensityTexture = ~0u;
    float frameBlend = 0;
    float3 emissionColor = float3(0); // Isotropic radiance per unit optical depth, j(x) = sigma_t(x) * emissionColor.
    glm::mat4 localToWorld{1};
    bool selfShadowing = false;
    uint8_t reserved[3]{}; // Keep the byte-hashed scene table free of uninitialized padding.

    glm::mat4 TextureToWorld() const
    {
        return glm::scale(glm::translate(localToWorld, boundsMin), boundsMax - boundsMin);
    }
};
#endif

// Only the inverse affine map and optical properties are needed during traversal.
struct GSFogVolume
{
    float4 textureU, textureV, textureW;
    float densityScale, maxDensity;
    float3 albedo;
    float anisotropy;
    uint32_t densityTexture, nextDensityTexture;
    float frameBlend;
    float3 emissionColor;
    uint32_t selfShadowing;
};
#ifdef __cplusplus
static_assert(sizeof(GSFogVolume) == 100);
#else
float3 FogCoordinates(GSFogVolume v, float4 world)
{
    return float3(dot(v.textureU, world), dot(v.textureV, world), dot(v.textureW, world));
}

bool IntersectFogBounds(GSFogVolume v, float3 origin, float3 dir, inout float t0, inout float t1)
{
    origin = FogCoordinates(v, float4(origin, 1));
    dir = FogCoordinates(v, float4(dir, 0)); // Keep t in world-space units.
    for (uint axis = 0; axis < 3; ++axis)
    {
        if (dir[axis] == 0)
        {
            if (origin[axis] < 0.0f || origin[axis] >= 1.0f)
                return false;
            continue;
        }
        float a = -origin[axis] / dir[axis];
        float b = (1.0f - origin[axis]) / dir[axis];
        t0 = max(t0, min(a, b));
        t1 = min(t1, max(a, b));
    }
    return t1 > t0;
}
#endif
