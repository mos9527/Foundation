#pragma once
#ifdef __cplusplus
#include <Math/Math.hpp>
#include <cstdint>
using Foundation::Math::float3;
#endif

// World-space box enclosing a scalar GPUScene 3D texture (red channel, mip zero).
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
};
#ifdef __cplusplus
static_assert(sizeof(GSVolume) == 72);
#endif
