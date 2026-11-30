import IMath;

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
