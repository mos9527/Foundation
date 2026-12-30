#pragma once

// Largest finite R11G11B10 values. FP16's 65504 would overflow the packed channels.
static const float3 kPackedHDRMax = float3(65024, 65024, 64512);

float3 LimitRasterColor(float3 value, uint packedHDR)
{
    return packedHDR ? min(value, kPackedHDRMax) : value;
}

// Quantize to 6/6/5 fraction bits before the image store. A shared 18-bit
// random offset gives stochastic rounding, or pass zero for truncation.
float3 QuantizePackedHDR(float3 value, uint offset)
{
    value = clamp(value, 0, kPackedHDRMax);
    // Shift subnormals into the first normal bin to get constant spacing.
    const float minNormal = 1.0f / 16384.0f;
    float3 bias = select(value < minNormal, float3(minNormal), float3(0));
    uint3 bits = asuint(value + bias) + uint3(offset >> 1, offset >> 1, offset);
    return asfloat(bits & uint3(0xfffe0000u, 0xfffe0000u, 0xfffc0000u)) - bias;
}

// Match a nonnegative FP16 image store followed by a load in a fused pass.
float3 TruncateFP16(float3 value)
{
    uint3 packed = f32tof16(value);
    return f16tof32(packed - uint3(f16tof32(packed) > value));
}

float3 StoredRadiance(float3 value, uint packedHDR)
{
    return packedHDR ? QuantizePackedHDR(value, 0) : TruncateFP16(value);
}
