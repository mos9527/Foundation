#pragma once

// Lighting writes one R32_UINT layer for each enabled screen-space consumer.
// The diffuse layer contains the AO-weighted ambient term before albedo (RGB9E5).
uint PackScreenDiffuse(float3 value)
{
    value = clamp(value, 0, 65408);
    float peak = max(value.r, max(value.g, value.b));
    uint exponent = uint(max(0, int(asuint(peak) >> 23) - 111));
    float scale = asfloat((151u - exponent) << 23); // 2^(24 - exponent)
    if (peak * scale >= 511.5f)
    {
        ++exponent;
        scale *= .5f;
    }
    uint3 q = uint3(value * scale + .5f);
    return q.r | (q.g << 9) | (q.b << 18) | (exponent << 27);
}

float3 UnpackScreenDiffuse(uint packed)
{
    uint3 q = uint3(packed, packed >> 9, packed >> 18) & 511u;
    return float3(q) * asfloat(((packed >> 27) + 103u) << 23);
}

// SSR evaluates a different direction from the base reflection. Keep the mirror
// irradiance in FP16, its support and the sky visibility in UNORM8.
uint PackScreenReflection(float2 live, float sky)
{
    uint2 weights = uint2(saturate(float2(live.y, sky)) * 255 + .5f);
    return f32tof16(live.x) | (weights.x << 16) | (weights.y << 24);
}

void UnpackScreenReflection(uint packed, out float2 live, out float sky)
{
    live = float2(f16tof32(packed & 65535u), ((packed >> 16) & 255u) / 255.f);
    sky = (packed >> 24) / 255.f;
}
