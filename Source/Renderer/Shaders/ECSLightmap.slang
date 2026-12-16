// One group per covered lightmap texel. Each submission handles bounded sample ranges.
#include "IPathTracing.slang"
import IScreenSpace;
import ITransmission;

struct LightmapBatch
{
    uint first, count, total, bounces;
    uint seed, indirect, lightBVH, sun;
};
[[vk::push_constant]] LightmapBatch batch;
StructuredBuffer<uint> contributors;
#include "IBakeLighting.h"

struct Surface
{
    float3 position;
    uint pixel;
    float3 geometric;
    float3 normal;
};
StructuredBuffer<Surface> surfaces;
RWStructuredBuffer<float4> sums;

// The receiver is not a bounce. Transport after its first hit follows the
// probe baker's diffuse model, including MIS on emissive triangle hits.
float3 IncidentRadiance(float3 p, float3 n, float3 d, inout PCG rng)
{
    float3 L = 0, beta = 1;
    float prevPDF = .5f / Pi;
    for (uint bounce = 0; bounce <= batch.bounces; ++bounce)
    {
        bool include = bounce > 0 || !batch.indirect;
        HitPayload hit;
        if (!ProbeTraceRay(p, d, INF, rng, hit))
        {
            if (include) L += beta * ProbeSky(d);
            break;
        }
        GSInstance inst = LoadSceneInstance(hit.instance);
        GSMaterial m = LoadMaterial(inst.materialIndex);
        HitState h = GetHitState(inst.resourceOffset, hit.primitive, hit.bary, inst, p, d, hit.hitT);
        if (include && any(m.emissiveFactor > 0))
            L += beta * EvaluateClusterEmission(hit.instance, h.uv, float3(0, 0, -dot(h.geometryNormal, d)))
                 * EmissionWeight(inst, hit, LightSampleContext(p, n), d, prevPDF);
        if (bounce == batch.bounces) break;
        beta *= ProbeDiffuseAlbedo(m, h.uv);
        if (!any(beta > 0)) break;
        n = dot(h.geometryNormal, d) > 0 ? -h.geometryNormal : h.geometryNormal;
        p = OffsetRay(h.position, n);
        L += beta * ProbeDirect(p, n, rng);
        d = quatRotateToZ(n).conjugate().rotate(SampleCosineHemisphere(rng.sample2D()));
        prevPDF = saturate(dot(n, d)) / Pi;
    }
    return L;
}

groupshared float4 samples[4][64];

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    Surface s = surfaces[group.x];
    if (lane < batch.count)
    {
        uint index = batch.first + lane;
        PCG rng = PCG(uint2(s.pixel, batch.seed), index);
        float3 p = OffsetRay(s.position, s.geometric);
        // Stratify elevation over the full bake, independent of dispatch boundaries.
        float z = (float(index) + rng.sample()) / float(batch.total);
        float phi = (2 * Pi) * rng.sample();
        float2 xy = sqrt(saturate(1 - z*z)) * float2(cos(phi), sin(phi));
        float3 d = quatRotateToZ(s.geometric).conjugate().rotate(float3(xy, z));
        float3 ray = IncidentRadiance(p, s.geometric, d, rng) * (2 * Pi);
        float3 wi = 0, light = 0;
        if (!batch.indirect) light = SampleBakeLight(p, s.geometric, rng, 0, true, wi);
        float3 ref = (ray * saturate(dot(s.normal, d)) + light * saturate(dot(s.normal, wi))) / Pi;
        samples[0][lane] = float4((ray + light) * .2820947918f, 0);
        // SHEvalBasis9 order Y, Z, X. The first-order cosine kernel is 2/3.
        [unroll] for (uint i = 0; i < 3; ++i)
        {
            uint axis = (i + 1) % 3;
            samples[i+1][lane] = float4((ray*d[axis] + light*wi[axis]) * (.4886025119f * (2.f/3.f)), ref[i]);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (lane < 4)
    {
        uint address = group.x * 4 + lane;
        float4 v = batch.first ? sums[address] : 0;
        for (uint i = 0; i < batch.count; ++i) v += samples[lane][i];
        if (batch.first + batch.count == batch.total) v /= float(batch.total);
        sums[address] = v;
    }
}
