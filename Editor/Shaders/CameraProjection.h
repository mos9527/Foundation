#pragma once
// Inverse of the ray mappings in CameraLens.h. View space looks down -Z.
#ifdef __cplusplus
#include <Math/Math.hpp>
#include <Renderer/Shaders/Flags.h>
namespace Editor
{
using namespace Foundation::Math;
using std::atan2;
inline
#else
import IPTCamera;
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
    float theta = acos(clamp(-d.z, -1.f, 1.f));
    float halfFov = atan(tanHalfFov.y);
    float radius = projection == uint32_t(CameraProjection::FisheyeEquisolid)
        ? sin(.5f * theta) / sin(.5f * halfFov)
        : theta / halfFov;
    return float2(d.x / aspect, d.y) * (radius / max(length(float2(d.x, d.y)), 1e-6f));
}
#ifdef __cplusplus
}
#else
// Markers are drawn in display space. Their depth still matches the underlying renderer:
// view Z for a perspective source, radial distance for native progressive lenses.
float4 ProjectOverlayPosition(UBO camera, float3 view)
{
    if (IsMatrixProjection(camera.displayProjection))
    {
        float4 clip = mul(camera.proj, float4(view, 1));
        clip.xy -= camera.rasterJitterNDC * clip.w;
        return clip;
    }
    float dist = max(length(view), 1e-6f);
    float2 ndc = ProjectLensDirection(view / dist, camera.displayProjection, camera.displayTanHalfFov,
                                       camera.fbWidth / camera.fbHeight);
    float w = IsMatrixProjection(camera.cameraProjection) ? -view.z : dist;
    return float4(ndc * w, camera.zNear, w);
}

int2 OverlayDepthPixel(UBO camera, float2 pixel, float2 extent)
{
    float2 uv;
    if (!DisplayToRenderUV(camera, pixel / extent, uv)) discard;
    uv += camera.rasterJitterNDC * float2(.5f, -.5f);
    return int2(clamp(uv * extent, 0.f, extent - 1.f));
}
#endif
