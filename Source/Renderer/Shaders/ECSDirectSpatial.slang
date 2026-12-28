#include "IRasterReconstruction.slang"

Texture2DArray<float4> temporalD, temporalS, moments, confidence;
RWTexture2DArray<float4> filteredD, filteredS;

float2 Filter(uint3 at, float3 n, float roughness, float3 p, float z, uint id, out float3 d, out float3 s)
{
    float4 centerD = temporalD[at], centerS = temporalS[at];
    d = centerD.rgb;
    s = centerS.rgb;
    bool valid = centerD.a > 0;
    if (!settings.spatial) return valid ? 1 : 0;

    float4 m = moments[at];
    float2 sigma = sqrt(max(m.yw*m.yw - m.xz*m.xz, 0));
    float2 error = sigma / max(m.xz, .01f);
    float4 c = confidence[at];
    bool fresh = centerD.a <= 2;
    // A skipped phase can have a young but already stable history. A new
    // receiver has zero history agreement, which supplies its initial support.
    float2 strength = valid ? saturate(error * 2 + (1 - c.zw) * .5f) * (1 - c.xy) : 1;
    if (all(strength < .05f)) return 1;
    float2 total = valid ? 1 : 0;
    float2 energy = float2(Energy(d), Energy(s));
    float2 width = max(sigma * 2, .02f + energy * .15f);
    float angle = frac(dot(float2(at.xy), float2(.06711056f, .00583715f)) * 52.982f +
                       globalParams.frameNumber * .618034f) * 6.283185f;
    int count = fresh ? 8 : 4;
    // A hole needs immediate neighbors from the complementary sampling phase.
    for (int i = 0; i < count; ++i)
    {
        float a = angle + i * 2.399963f;
        float2 offset = float2(cos(a), sin(a)) * sqrt(float(i + 1)) * 1.3f;
        if (!valid)
        {
            int t = i < 4 ? i : i + 1;
            offset = float2(t % 3 - 1, t / 3 - 1);
        }
        int2 pos = int2(at.xy) + int2(round(offset));
        if (any(uint2(pos) >= GridSize())) continue;
        uint3 tap = uint3(pos, at.z);
        float4 nd = temporalD[tap];
        if (nd.a <= 0) continue;
        uint2 pixel = Receiver(tap.xy);
        if (instanceID[pixel] != id) continue;
        float3 nn = unpackUnitOctahedralSnorm(RT1[pixel].xy * 2 - 1);
        float cosine = saturate(dot(n, nn));
        if (cosine < .8f) continue;
        float3 q = ReconstructScreenPosition(pixel, depth[pixel], float2(RenderSize()), globalParams.inverseViewProj);
        float plane = abs(dot(n, q - p)) / max(z, .001f);
        if (plane > .03f) continue;
        float3 ns = temporalS[tap].rgb;
        float dr = RT0[pixel].a - roughness;
        float2 w = exp2(-16000 * plane * plane - .06f * dot(offset, offset));
        w *= exp2(-float2(12, 16 / max(roughness * roughness, .02f)) * (1 - cosine) - float2(0, 64 * dr * dr));
        if (valid)
            w *= strength * exp2(-abs(float2(Energy(nd.rgb), Energy(ns)) - energy) / width);
        total += w;
        d += nd.rgb * w.x;
        s += ns * w.y;
    }
    d /= max(total.x, 1e-5f);
    s /= max(total.y, 1e-5f);
    return float2(total > 1e-5f);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 at : SV_DispatchThreadID)
{
    if (any(at >= GridSize())) return;
    uint2 pixel = Receiver(at);
    float4 packed = RT1[pixel];
    bool surface = depth[pixel] > EPS && !RasterUnlit(packed);
    float3 p = surface ? ReconstructScreenPosition(pixel, depth[pixel], float2(RenderSize()), globalParams.inverseViewProj) : 0;
    float z = -mul(globalParams.view, float4(p, 1)).z;
    float3 n = unpackUnitOctahedralSnorm(packed.xy * 2 - 1);
    for (uint j = 0; j < settings.streams; ++j)
    {
        uint3 tap = uint3(at, j);
        float3 d = 0, s = 0;
        float2 valid = 0;
        if (surface)
            valid = Filter(tap, n, RT0[pixel].a, p, z, instanceID[pixel], d, s);
        // With both filters disabled, recover the compensated raw estimator.
        float scale = j == 0 ? settings.bypassScale : 1;
        filteredD[tap] = float4(min(d * valid.x * scale, 65504), valid.x);
        filteredS[tap] = float4(min(s * valid.y * scale, 65504), valid.y);
    }
}
