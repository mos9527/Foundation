#pragma once
// Inverse of the ray mappings in IPathTracing.slang. View space looks down -Z.
#ifdef __cplusplus
#include <Math/Math.hpp>
#include <Renderer/Shaders/Flags.h>
namespace Editor
{
using namespace Foundation::Math;
using std::atan2;
inline
#endif
float2 ProjectLensDirection(float3 d, uint32_t projection, float2 tanHalfFov, float aspect)
{
    const float piValue = 3.14159265358979323846f;
    if (projection == uint32_t(CameraProjection::Panoramic))
        return float2(atan2(d.x, -d.z), 2.f * asin(clamp(d.y, -1.f, 1.f))) / piValue;

    if (projection == uint32_t(CameraProjection::Panini))
    {
        float width = tan(.5f * atan(tanHalfFov.x));
        float denom = max(length(float2(d.x, d.z)) - d.z, 1e-6f);
        return float2(d.x, d.y * aspect) / (width * denom);
    }
    float radius = acos(clamp(-d.z, -1.f, 1.f)) / atan(tanHalfFov.y);
    return float2(d.x / aspect, d.y) * (radius / max(length(float2(d.x, d.y)), 1e-6f));
}
#ifdef __cplusplus
}
#endif
