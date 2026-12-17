/**
 * @file
 * @brief Sample cosine-convolved spherical harmonics from the probe atlas.
 * @note References:
 *  - Real-time Global Illumination by Precomputed Local Reconstruction from Sparse Radiance Probes
 *    - https://arisilvennoinen.github.io/Projects/RTGI/index.html
 *  - Gaussian Compression for Precomputed Indirect Illumination
 *    - https://doi.org/10.1145/3721238.3730758
 *  - Frequency-Aware Spatial-Angular Gaussians for Efficient Global Illumination Precomputation and Real-Time Rendering
 *    - https://onlinelibrary.wiley.com/doi/10.1111/cgf.70542
 *  - Unity APV DecodeSH, for comparison with our signed FP16 bands
 *    - https://github.com/Unity-Technologies/Graphics/blob/09e812d2cbd497aa507fe67c07319cd9e384388c/Packages/com.unity.render-pipelines.core/Runtime/Lighting/ProbeVolume/DecodeSH.hlsl#L9-L30
 */

#pragma once
import IBindless;

// All planes share filter coordinates. L0 uses RGB9E5 and the signed bands use
// RGBA16F. Coefficients are already cosine convolved and divided by pi.
SamplerState probeSampler;

struct ProbeSH { float3 coeff[9]; };

uint3 ProbeTileCoord(GSProbeVolume v, uint tile)
{
    uint w = v.atlasWidth;
    return uint3(tile % w, tile / w % w, tile / (w*w));
}

float3 ProbeUVW(GSProbeVolume v, uint tile, float3 local)
{
    return (float3(4 * ProbeTileCoord(v, tile)) + .5 + clamp(local, 0, 3)) * v.atlasInvExtent;
}

ProbeSH SampleProbeSH(GSProbeVolume v, uint tile, float3 local)
{
    float3 uvw = ProbeUVW(v, tile, local);
    ProbeSH sh;
    sh.coeff[0] = gTextures3D[NonUniformResourceIndex(v.atlasTextures[0])].SampleLevel(probeSampler, uvw, 0).rgb;
    [unroll] for (uint group = 0; group < 2; ++group)
    {
        uint i = 1 + 3*group;
        float4 a = gTextures3D[NonUniformResourceIndex(v.atlasTextures[i])].SampleLevel(probeSampler, uvw, 0);
        float4 b = gTextures3D[NonUniformResourceIndex(v.atlasTextures[i+1])].SampleLevel(probeSampler, uvw, 0);
        float4 c = gTextures3D[NonUniformResourceIndex(v.atlasTextures[i+2])].SampleLevel(probeSampler, uvw, 0);
        uint j = 1 + 4*group;
        sh.coeff[j]   = a.xyz;
        sh.coeff[j+1] = float3(a.w, b.xy);
        sh.coeff[j+2] = float3(b.zw, c.x);
        sh.coeff[j+3] = c.yzw;
    }
    return sh;
}

float3 EvaluateProbeSH(ProbeSH sh, float basis[9])
{
    float3 value = 0;
    [unroll] for (uint j = 0; j < 9; ++j)
        value += basis[j] * sh.coeff[j];
    return value;
}
