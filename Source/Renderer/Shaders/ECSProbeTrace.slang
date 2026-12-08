// Camera-independent Lambertian path tracer. Only the active batch is reduced here.
#include "IPathTracing.slang"
import IScreenSpace;
import ITransmission;

struct ProbeBatch
{
    float3 lower;
    uint firstProbe;
    float3 upper;
    uint firstSample;
    uint3 counts;
    uint batchSize;
    uint totalSamples;
    uint bounces;
    uint seed;
};
[[vk::push_constant]] ProbeBatch batch;
StructuredBuffer<uint> contributors;
RWStructuredBuffer<float3> probeSums;

bool ProbeTraceRay(float3 p, float3 d, float limit, inout PCG rng, out HitPayload hit)
{
    hit = {};
    RayDesc ray;
    ray.Origin = p;
    ray.Direction = d;
    ray.TMin = EPS_TMin;
    ray.TMax = limit;
    // Test even opaque candidates so excluded receivers never participate in shadow queries either.
    RayQuery<RAY_FLAG_FORCE_NON_OPAQUE> q;
    q.TraceRayInline(TLAS, RAY_FLAG_FORCE_NON_OPAQUE, uint(GSRayMask::Mesh), ray);
    while (q.Proceed())
    {
        if (q.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE) continue;
        uint id = q.CandidateInstanceID();
        if (!contributors[id]) continue;
        GSInstance inst = LoadSceneInstance(id);
        GSMaterial m = LoadMaterial(inst.materialIndex);
        float alpha = m.baseColorFactor.a;
        if (m.baseColorTexture != ~0u || GSInstanceTransmits(inst))
        {
            float2 uv = GetHitUV(inst.resourceOffset, q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), inst);
            if (m.baseColorTexture != ~0u)
                alpha *= gTextures2D[NonUniformResourceIndex(m.baseColorTexture)].SampleLevel(gTexSampler, uv, 0).a;
            alpha = RasterCoverageOpacity(alpha, SampleMaterialTransmission(m, uv, gTexSampler));
        }
        if (alpha >= 1 || rng.sample() < alpha) q.CommitNonOpaqueTriangleHit();
    }
    if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return false;
    hit.instance = q.CommittedInstanceID();
    hit.primitive = q.CommittedPrimitiveIndex();
    hit.bary = q.CommittedTriangleBarycentrics();
    hit.hitT = q.CommittedRayT();
    return true;
}

float3 ProbeSky(float3 d)
{
    GSLight env = LoadSceneLight(0);
    float3 sky = env.color * env.power;
    if (globalParams.hasEnvMap && GSLightHasFlag(env, uint(GSLightFlagsBits.EnvironmentMap)))
        sky *= gTextures2D[NonUniformResourceIndex(globalParams.envMapTextureIndex)]
            .SampleLevel(gTexSampler, EnvMapDirToUV(d, radians(env.params.x)), 0).rgb;
    return sky;
}

// One uniform choice among analytic lights and emissive clusters. The sky is sampled by escape only.
uint SourceCount() { return globalParams.lights.count - 1 + globalParams.emissiveClusters.count; }

float3 ProbeDirect(float3 origin, float3 normal, inout PCG rng)
{
    uint count = SourceCount();
    if (!count) return 0;
    uint index = min(uint(rng.sample() * count), count - 1);
    LightSampleContext ctx = LightSampleContext(origin, normal);
    LightLiSample s;
    bool emitter = index >= globalParams.lights.count - 1;
    if (emitter)
    {
        uint cluster = index - (globalParams.lights.count - 1);
        if (!contributors[GetEmissiveCluster(cluster).instanceIndex]) return 0;
        s = SampleEmissiveCluster(cluster, ctx, rng.sample(), rng.sample2D());
    }
    else
        s = SampleAnalyticLight(LoadSceneLight(index + 1), ctx, rng.sample2D());
    float cosinePDF = saturate(dot(normal, s.wi)) / Pi;
    if (s.pdf <= 0 || cosinePDF <= 0 || s.dist <= EPS_TMin * 2) return 0;
    HitPayload blocker;
    if (ProbeTraceRay(origin, s.wi, s.dist * 0.9999f, rng, blocker)) return 0;
    float pdf = s.pdf / count;
    float weight = emitter ? PowerHeuristic(1, pdf, 1, cosinePDF) : 1;
    return s.Li * (cosinePDF * weight / pdf);
}

float EmissionWeight(GSInstance inst, HitPayload hit, float3 origin, float3 direction, float prevPdf)
{
    if (prevPdf <= 0 || inst.emissiveClusterOffset == ~0u || GSInstanceIsDynamic(inst)) return 1;
    GSMesh mesh = GSLoadPrimitive<GSMesh>(gPrimBuffer, inst.resourceOffset);
    if (hit.primitive >= mesh.emissivePrimitiveMap.count) return 1;
    uint code = GSLoadPrimitive<uint>(gPrimBuffer, mesh.emissivePrimitiveMap.offset + hit.primitive * 4);
    if (code == ~0u) return 1;
    uint clusterIndex = inst.emissiveClusterOffset + (code >> 8);
    if (clusterIndex >= globalParams.emissiveClusters.count) return 1;
    GSEmissiveCluster c = GetEmissiveCluster(clusterIndex);
    uint tri = code & 255;
    if (tri >= c.triCount) return 1;
    float pmf = GSLoadPrimitive<GSAlias>(gPrimBuffer, c.aliasOffset + tri * sizeof(GSAlias)).prob;
    float3 a, b, v;
    float2 u0, u1, u2;
    LoadEmissiveClusterTriangle(c, tri, a, b, v, u0, u1, u2);
    TriangleLight light = TriangleLight(float3(1), a, b-a, v-a, true);
    float pdf = pmf * light.PDF_Li(LightSampleContext(origin, float3(0)), direction, true) / SourceCount();
    return PowerHeuristic(1, prevPdf, 1, pdf);
}

float3 TraceDiffusePath(float3 origin, float3 d, inout PCG rng)
{
    float3 beta = 1, L = 0;
    float prevPdf = 0;
    for (uint bounce = 0; bounce <= batch.bounces; ++bounce)
    {
        HitPayload hit;
        if (!ProbeTraceRay(origin, d, INF, rng, hit))
        {
            L += beta * ProbeSky(d);
            break;
        }
        GSInstance inst = LoadSceneInstance(hit.instance);
        HitState h = GetHitState(inst.resourceOffset, hit.primitive, hit.bary, inst, origin, d, hit.hitT);
        GSMaterial m = LoadMaterial(inst.materialIndex);
        float3 n = dot(h.geometryNormal, d) > 0 ? -h.geometryNormal : h.geometryNormal;
        if (any(m.emissiveFactor > 0))
            L += beta * EvaluateClusterEmission(hit.instance, h.uv, float3(0, 0, -dot(h.geometryNormal, d)))
                * EmissionWeight(inst, hit, origin, d, prevPdf);
        if (bounce == batch.bounces) break;
        float3 albedo = m.baseColorFactor.rgb;
        if (m.baseColorTexture != ~0u)
            albedo *= gTextures2D[NonUniformResourceIndex(m.baseColorTexture)].SampleLevel(gTexSampler, h.uv, 0).rgb;
        float metal = m.metallicFactor;
        if (m.metallicRoughnessTexture != ~0u)
            metal *= gTextures2D[NonUniformResourceIndex(m.metallicRoughnessTexture)].SampleLevel(gTexSampler, h.uv, 0).b;
        beta *= saturate(albedo) * (1 - saturate(metal));
        if (!any(beta > 0)) break;
        origin = OffsetRay(h.position, n);
        L += beta * ProbeDirect(origin, n, rng);
        d = quatRotateToZ(n).conjugate().rotate(SampleCosineHemisphere(rng.sample2D()));
        prevPdf = saturate(dot(n, d)) / Pi;
    }
    return L;
}

groupshared float3 samples[64];
groupshared float3 directions[64];

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    uint id = batch.firstProbe + group.x;
    uint3 size = batch.counts;
    uint3 ijk = uint3(id % size.x, (id / size.x) % size.y, id / (size.x * size.y));
    float3 p = lerp(batch.lower, batch.upper, (float3(ijk) + 0.5f) / float3(size));
    if (lane < batch.batchSize)
    {
        uint index = batch.firstSample + lane;
        PCG rng = PCG(uint2(id, batch.seed), index);
        PCG rotation = PCG(uint2(id, batch.seed), 0, 123);
        float z = 1 - 2 * (index + rng.sample()) / batch.totalSamples;
        float phi = 2 * Pi * frac(reversebits(index) * (1.0f / 4294967296.0f) + rotation.sample());
        float3 d = float3(sqrt(saturate(1 - z*z)) * float2(cos(phi), sin(phi)), z);
        directions[lane] = d;
        samples[lane] = TraceDiffusePath(p, d, rng);
    }
    GroupMemoryBarrierWithGroupSync();
    if (lane < 9)
    {
        float3 sum = 0;
        for (uint i = 0; i < batch.batchSize; ++i)
        {
            float basis[9];
            SHEvalBasis9(directions[i], basis);
            sum += samples[i] * basis[lane];
        }
        probeSums[group.x * 9 + lane] = sum;
    }
}
