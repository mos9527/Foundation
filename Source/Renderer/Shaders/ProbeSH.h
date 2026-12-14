#pragma once
import IBindless;

// The seven planes share coordinates. Coefficients are cosine convolved and
// divided by pi. Filtering happens before decoding the two constant tile scales.
ByteAddressBuffer probes;
SamplerState probeSampler;

struct ProbeSH { float3 coeff[9]; };

uint3 ProbeTileOrigin(GSProbeVolume v, uint tile)
{
    uint w = v.atlasWidth;
    return 4 * uint3(tile % w, tile / w % w, tile / (w*w));
}

float3 ProbeUVW(GSProbeVolume v, uint tile, float3 local)
{
    return (float3(ProbeTileOrigin(v, tile)) + .5 + clamp(local, 0, 3)) * v.atlasInvExtent;
}

ProbeSH SampleProbeSH(GSProbeVolume v, uint tile, float3 local)
{
    float3 uvw = ProbeUVW(v, tile, local);
    uint packed = GSLoad<uint>(probes, v.atlasScales + tile);
    float2 scale = f16tof32(uint2(packed & 65535u, packed >> 16));
    ProbeSH sh;
    sh.coeff[0] = gTextures3D[NonUniformResourceIndex(v.atlasTextures[0])].SampleLevel(probeSampler, uvw, 0).rgb;
    [unroll] for (uint group = 0; group < 2; ++group)
    {
        uint i = 1 + 3*group;
        float4 a = gTextures3D[NonUniformResourceIndex(v.atlasTextures[i])].SampleLevel(probeSampler, uvw, 0);
        float4 b = gTextures3D[NonUniformResourceIndex(v.atlasTextures[i+1])].SampleLevel(probeSampler, uvw, 0);
        float4 c = gTextures3D[NonUniformResourceIndex(v.atlasTextures[i+2])].SampleLevel(probeSampler, uvw, 0);
        uint j = 1 + 4*group;
        sh.coeff[j]   = a.xyz * (group == 0 ? scale.x : scale.y);
        sh.coeff[j+1] = float3(a.w, b.xy) * (group == 0 ? scale.x : scale.y);
        sh.coeff[j+2] = float3(b.zw, c.x) * (group == 0 ? scale.x : scale.y);
        sh.coeff[j+3] = c.yzw * scale.y;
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
