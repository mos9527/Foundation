// Camera-independent Lambertian path tracer. Only the active batch is reduced here.
#include "IPathTracing.slang"
import IScreenSpace;
import ITransmission;

struct ProbeBatch
{
    uint firstSample, batchSize, totalSamples, bounces;
    uint seed, mode, stride, relight;
    float3 center;
    float halfArc;
    float3 tangent;
    uint sun;
};
[[vk::push_constant]] ProbeBatch batch;
StructuredBuffer<uint> contributors;
struct ProbeTask { float3 position; uint id; };
StructuredBuffer<ProbeTask> tasks;
RWStructuredBuffer<float4> probeSums;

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
    else if (index + 1 == batch.sun) return 0;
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

float3 TraceDiffusePath(float3 origin, float3 d, inout PCG rng, float3 sunDir,
    out float4 escape, out float3 throughput, out float3 solar)
{
    escape = 0;
    throughput = solar = 0;
    float3 beta = 1, L = 0;
    float prevPdf = 0;
    for (uint bounce = 0; bounce <= batch.bounces; ++bounce)
    {
        HitPayload hit;
        if (!ProbeTraceRay(origin, d, INF, rng, hit))
        {
            if (batch.relight)
            {
                escape = float4(d, bounce ? 2.0 : 1.0);
                throughput = beta;
            }
            else L += beta * ProbeSky(d);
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
        if (batch.sun)
        {
            HitPayload blocker;
            float cosine = saturate(dot(n, sunDir));
            if (cosine > 0 && !ProbeTraceRay(origin, sunDir, INF, rng, blocker))
                solar += beta * (cosine / Pi);
        }
        d = quatRotateToZ(n).conjugate().rotate(SampleCosineHemisphere(rng.sample2D()));
        prevPdf = saturate(dot(n, d)) / Pi;
    }
    return L;
}

// Four stratified rays per octahedral texel. Keep signed clearance separate from the moments.
float4 ProbeGeometry(float3 p, uint lane, inout PCG rng)
{
    float2 tile = float2(lane & 7, lane >> 3);
    float2 moments = 0;
    float nearest = batch.halfArc, backfaces = 0;
    for (uint i = 0; i < 4; ++i)
    {
        float2 uv = (tile + (float2(i & 1, i >> 1) + .5) * .5) * .25 - 1;
        float3 d = unpackUnitOctahedralSnorm(uv);
        HitPayload hit;
        float dist = 1;
        // A deep solid can extend beyond the local moment range. Classify it using the full ray.
        if (ProbeTraceRay(p, d, INF, rng, hit))
        {
            GSInstance inst = LoadSceneInstance(hit.instance);
            HitState h = GetHitState(inst.resourceOffset, hit.primitive, hit.bary, inst, p, d, hit.hitT);
            bool back = dot(h.geometryNormal, d) > 0;
            if (back) backfaces += .25;
            if (hit.hitT < abs(nearest)) nearest = back ? -hit.hitT : hit.hitT;
            dist = saturate(hit.hitT / batch.halfArc);
        }
        moments += float2(dist, dist*dist) * .25;
    }
    return float4(moments, nearest, backfaces);
}

groupshared float3 samples[64];
groupshared float3 directions[64];
groupshared float4 escapes[64];
groupshared float3 throughputs[64];
groupshared float4 solarSamples[64];

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    ProbeTask task = tasks[group.x];
    uint id = task.id;
    uint index = batch.firstSample + lane;
    PCG rng = PCG(uint2(id, batch.seed), index);
    if (batch.mode)
    {
        probeSums[group.x*batch.stride + lane] = ProbeGeometry(task.position, lane, rng);
        return;
    }
    if (lane < batch.batchSize)
    {
        // Each 64-path block spans the whole sphere, including when a probe converges early.
        uint start = index & ~63u;
        uint count = min(64u, batch.totalSamples - start);
        PCG rotation = PCG(uint2(id, batch.seed), start, 123);
        float z = 1 - 2 * (index - start + rng.sample()) / count;
        float phi = 2 * Pi * frac(reversebits(index - start) * (1.0f / 4294967296.0f) + rotation.sample());
        // Randomize the polar axis as well to decorrelate stratification from walls.
        float axisZ = 2 * rotation.sample() - 1;
        float axisPhi = 2 * Pi * rotation.sample();
        float3 axis = float3(sqrt(saturate(1-axisZ*axisZ))*float2(cos(axisPhi),sin(axisPhi)), axisZ);
        float3 d = quatRotateToZ(axis).conjugate().rotate(float3(sqrt(saturate(1-z*z))*float2(cos(phi),sin(phi)),z));
        directions[lane] = d;
        uint slot = min(4u, uint(5 * rotation.sample() + (index-start)) % 5u);
        float theta = (float(slot)*.5 - 1) * batch.halfArc;
        float3 sunDir = -(cos(theta)*batch.center + sin(theta)*batch.tangent);
        float4 escape;
        float3 throughput, solar;
        samples[lane] = TraceDiffusePath(task.position, d, rng, sunDir, escape, throughput, solar);
        if (batch.relight)
        {
            escapes[lane] = escape;
            throughputs[lane] = throughput;
            solarSamples[lane] = float4(solar*5, float(slot));
        }
    }
    GroupMemoryBarrierWithGroupSync();
    // Each column holds nine RGB coefficients. Visibility uses the fourth component of column zero.
    uint columns = batch.sun ? 10 : (batch.relight ? 5 : 1);
    for (uint k = lane; k < 9 * columns; k += 64)
    {
        uint col = k / 9;
        float4 sum = 0;
        for (uint i = 0; i < batch.batchSize; ++i)
        {
            float basis[9];
            SHEvalBasis9(directions[i], basis);
            float4 v = 0;
            if (!col)
            {
                v.xyz = samples[i];
                if (batch.relight) v.w = escapes[i].w == 1 ? 1 : 0;
            }
            else if (col <= 4 && escapes[i].w == 2)
            {
                float sky[9];
                SHEvalBasis9(escapes[i].xyz, sky);
                v.xyz = throughputs[i] * sky[col-1];
            }
            else if (col >= 5 && solarSamples[i].w == float(col-5))
                v.xyz = solarSamples[i].xyz;
            sum += v * basis[k%9];
        }
        probeSums[group.x * batch.stride + k] = sum;
    }
}
