#pragma once

#ifdef __cplusplus
#include <Math/Math.hpp>
#include "Flags.h"
namespace Foundation::Math
{
#define LENS_FN inline
#else
#define LENS_FN public
#endif

// Both fisheyes measure radius in half-frame heights and take a vertical FOV.
LENS_FN float FisheyeAngle(float radius, float halfFov, uint32_t projection)
{
    return projection == uint32_t(CameraProjection::FisheyeEquisolid)
        ? 2.f * asin(clamp(radius * sin(halfFov * .5f), 0.f, 1.f))
        : radius * halfFov;
}

// Shared by progressive primary rays and the inverse lookup into a perspective render.
LENS_FN float3 LensViewDirection(float2 ndc, float aspect, float2 tanHalfFov, uint32_t projection)
{
    const float piValue = 3.14159265358979323846f;
    if (projection == uint32_t(CameraProjection::Panoramic))
    {
        float phi = ndc.x * piValue;
        float theta = clamp(.5f - .5f * ndc.y, 0.f, 1.f) * piValue;
        return float3(sin(theta) * sin(phi), cos(theta), -sin(theta) * cos(phi));
    }
    if (projection == uint32_t(CameraProjection::Panini))
    {
        // Panini with d = 1.
        float width = tan(.5f * atan(tanHalfFov.x));
        float x = ndc.x * width;
        float cosPhi = (1.f - x*x) / (1.f + x*x);
        return normalize(float3(x * (1.f + cosPhi), ndc.y * width * (1.f + cosPhi) / aspect, -cosPhi));
    }
    float2 radial = ndc * float2(aspect, 1.f);
    float radius = length(radial);
    float theta = min(FisheyeAngle(radius, atan(tanHalfFov.y), projection), piValue - 1e-5f);
    float2 axis = radius > 1e-5f ? radial / radius : float2(0.f);
    return float3(axis * sin(theta), -cos(theta));
}

#undef LENS_FN
#ifdef __cplusplus
}
#endif
