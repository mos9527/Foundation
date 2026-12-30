import IMath;
import IFlags;
import ICommon;
#include "CameraLens.h"

public float2 PTSampleCameraPixel<S : ISampler>(uint2 pixel, inout S rng, bool debugView = false)
{
    float2 jitter = lerp(float2(-0.5f), float2(0.5f), rng.sample2D());
    float2 pixelSample = float2(pixel) + 0.5f;
    if (!debugView)
        pixelSample += jitter;
    return pixelSample;
}

public float2 PTCameraNDC(float2 pixelSample, float2 extent)
{
    float2 ndc = pixelSample / extent * 2.0f - 1.0f;
    ndc.y = -ndc.y;
    return ndc;
}

public float3 PTPinholeRayDirection(float2 pixelSample, float2 extent, float2 tanHalfFov, float4x4 inverseView)
{
    float2 ndc = PTCameraNDC(pixelSample, extent);
    float3 viewDirection = normalize(float3(ndc * tanHalfFov, -1.0f));
    return normalize(mul(inverseView, float4(viewDirection, 0.0f)).xyz);
}

// Direction through the supplied pixel sample before applying depth of field.
public float3 PTPrimaryRayDirection(float2 pixelSample, float2 extent, float2 tanHalfFov,
                                    float4x4 inverseView, uint32_t projection)
{
    if (IsMatrixProjection(projection))
        return PTPinholeRayDirection(pixelSample, extent, tanHalfFov, inverseView);

    float3 direction = LensViewDirection(PTCameraNDC(pixelSample, extent), extent.x / extent.y, tanHalfFov, projection);
    return normalize(mul(inverseView, float4(direction, 0)).xyz);
}

// Unjittered UVs, origin at top left. The progressive renderer already traced the display lens.
public bool DisplayToRenderUV(UBO camera, float2 uv, out float2 source)
{
    source = uv;
    if (camera.displayProjection == camera.cameraProjection)
        return true;

    float2 ndc = (uv - .5f) * float2(2, -2);
    float3 ray = LensViewDirection(ndc, camera.fbWidth / camera.fbHeight,
                                   camera.displayTanHalfFov, camera.displayProjection);
    if (ray.z >= 0.f)
        return false;
    source = ray.xy / (-ray.z * camera.cameraTanHalfFov) * float2(.5f, -.5f) + .5f;
    return all(source >= 0.f) && all(source <= 1.f);
}
