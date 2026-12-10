#define PROBE_RECONSTRUCT 1
#include "ECSProbeLighting.slang"

Texture2D<float4> probeSamples;
Texture2D<uint> instanceID;

// Both perspective and orthographic cameras use reversed device depth.
float ProbeViewDepth(float z)
{
    float4x4 p = globalParams.proj;
    return (p[2][3] - z * p[3][3]) / (p[2][2] - z * p[3][2]);
}

bool FilterProbeSamples(uint2 pixel, uint2 extent, float z, out float4 lighting)
{
    uint2 size, lo, hi, p0, p1;
    float2 f;
    probeSamples.GetDimensions(size.x, size.y);
    RasterFilterFootprint(pixel, extent, size, lo, hi, p0, p1, f);
    if (all(pixel == p0))
    {
        lighting = probeSamples[lo];
        return true;
    }
    float viewZ = ProbeViewDepth(z);
    float3 n = unpackUnitOctahedralSnorm(RT1[pixel].xy * 2 - 1);
    uint instance = instanceID[pixel];
    float total = 0;
    bool uncovered = false;
    lighting = 0;
    [unroll] for (uint y = 0; y < 2; ++y)
    [unroll] for (uint x = 0; x < 2; ++x)
    {
        float w = (x ? f.x : 1 - f.x) * (y ? f.y : 1 - f.y);
        uint2 source = uint2(x ? p1.x : p0.x, y ? p1.y : p0.y);
        if (w == 0 || instanceID[source] != instance) continue;
        float tapZ = depth[source];
        if (tapZ <= EPS) continue;
        float dz = abs(ProbeViewDepth(tapZ) - viewZ) / max(viewZ, EPS);
        float3 tapN = unpackUnitOctahedralSnorm(RT1[source].xy * 2 - 1);
        float cosine = dot(n, tapN);
        if (dz > .05 || cosine < .8) continue;
        float4 sample = probeSamples[uint2(x ? hi.x : lo.x, y ? hi.y : lo.y)];
        // Sky weight and specular occlusion share alpha. Resolve mixed coverage at the receiver.
        if (total > 0 && (sample.a > 0) != uncovered) return false;
        uncovered = sample.a > 0;
        w *= pow(saturate(cosine), 8) / (1 + 64 * dz);
        lighting += w * sample;
        total += w;
    }
    if (total <= 1e-6f) return false;
    lighting /= total;
    return true;
}

[shader("compute")]
[numthreads(8,8,1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    if (any(pixel >= extent)) return;
    float z = depth[pixel];
    float visibility = ProbeAmbientVisibility(pixel, extent, z);
    float4 lighting = float4(0, 0, 0, visibility);
    if (z > EPS)
    {
        if (FilterProbeSamples(pixel, extent, z, lighting))
        {
            lighting.rgb *= visibility;
            if (lighting.a > 0) lighting.a = visibility;
        }
        else
        {
            // Thin geometry can miss every reduced sample. Evaluate its own probe stencil.
            lighting = EvaluateProbePixel(pixel, extent, z, visibility);
        }
    }
    ambient[pixel] = lighting;
}
