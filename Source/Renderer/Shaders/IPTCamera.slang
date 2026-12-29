import IMath;
import IFlags;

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

    float2 ndc = PTCameraNDC(pixelSample, extent);
    float aspect = extent.x / extent.y;
    float3 direction;
    if (projection == uint(CameraProjection::Panoramic))
    {
        float phi = ndc.x * Pi;
        float theta = saturate(pixelSample.y / extent.y) * Pi;
        direction = float3(sin(theta) * sin(phi), cos(theta), -sin(theta) * cos(phi));
    }
    else if (projection == uint(CameraProjection::Panini))
    {
        // Panini projection with d = 1.
        float x = ndc.x * tan(0.5f * atan(tanHalfFov.x));
        float cosPhi = (1.0f - x*x) / (1.0f + x*x);
        float sinPhi = x * (1.0f + cosPhi);
        float tanTheta = ndc.y * tan(0.5f * atan(tanHalfFov.x)) * (1.0f + cosPhi) / aspect;
        direction = normalize(float3(sinPhi, tanTheta, -cosPhi));
    }
    else
    {
        float2 radial = ndc * float2(aspect, 1.0f);
        float radius = length(radial);
        // Radius is in half-frame heights. Both lenses use the vertical field of view.
        float halfFov = atan(tanHalfFov.y);
        float theta = projection == uint(CameraProjection::FisheyeEquisolid)
            ? 2.0f * asin(saturate(radius * sin(halfFov * 0.5f)))
            : radius * halfFov;
        theta = min(theta, Pi - EPS);
        float2 axis = radius > EPS ? radial / radius : float2(0);
        direction = float3(axis * sin(theta), -cos(theta));
    }
    return normalize(mul(inverseView, float4(direction, 0)).xyz);
}
