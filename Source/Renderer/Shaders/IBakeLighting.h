// Shared by the probe and surface diffuse bakers.
bool ProbeTraceRay(float3 p, float3 d, float limit, inout PCG rng, out HitPayload hit, bool anyHit = false,
                   float tMin = EPS_TMin)
{
    hit = {};
    RayDesc ray;
    ray.Origin = p;
    ray.Direction = d;
    ray.TMin = tMin;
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
                alpha *= MaterialSampleLevel(globalParams, m.baseColorTexture, m.baseColorUV, gTexSampler, uv, 0).a;
            alpha = RasterCoverageOpacity(alpha, SampleMaterialTransmission(globalParams, m, uv, gTexSampler));
        }
        if (alpha >= 1 || rng.sample() < alpha)
        {
            q.CommitNonOpaqueTriangleHit();
            if (anyHit) return true;
        }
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
        sky *= globalParams.envRadianceScale * gTextures2D[NonUniformResourceIndex(globalParams.envMapSkyIndex)]
            .SampleLevel(gTexSampler, EnvMapDirToUV(d, radians(env.params.x)), 0).rgb;
    return sky;
}

bool BakeCastsShadow(uint selection)
{
    // Authored sources retain the baker's existing visibility policy.
    if (selection == 1u && globalParams.envMapSkyIndex != globalParams.envMapTextureIndex)
        return GSLightHasFlag(LoadSceneLight(selection), uint(GSLightFlagsBits.UseShadow));
    return true;
}

// Keep the original uniform reference over non-sky lights and emissive clusters.
uint SourceCount() { return globalParams.lights.count - 1 + globalParams.emissiveClusters.count; }

// Surface SH projects radiance itself with a hemisphere proposal.
// Diffuse bounces use the cosine proposal and apply its Lambertian factor here.
float3 SampleBakeLight(float3 origin, float3 normal, inout PCG rng, float emissiveRange,
                       bool receiver, out float3 wi)
{
    wi = 0;
    uint count = SourceCount();
    if (!count) return 0;
    LightSampleContext ctx = LightSampleContext(origin, normal);
    uint selection;
    float selectionPMF;
    if (batch.lightBVH)
    {
        if (!SampleLightSelection(ctx, rng.sample(), selection, selectionPMF, false)) return 0;
    }
    else
    {
        uint index = 1 + min(uint(rng.sample() * count), count - 1);
        selection = index < globalParams.lights.count ? index :
            kLightSelectionClusterBit | (index - globalParams.lights.count);
        selectionPMF = 1.0f / count;
    }
    // The sky is evaluated on escape and the relightable sun has its own sample.
    // Masked draws are null events. Resampling would change the selection PMF.
    if (selection == 0 || selection == batch.sun) return 0;
    LightLiSample s;
    bool emitter = IsClusterSelection(selection);
    if (emissiveRange > 0 && !emitter) return 0;
    if (emitter)
    {
        uint cluster = SelectionIndex(selection);
        if (!contributors[GetEmissiveCluster(cluster).instanceIndex]) return 0;
        s = SampleEmissiveCluster(cluster, ctx, rng.sample(), rng.sample2D(), false);
    }
    else
        s = SampleAnalyticLight(LoadSceneLight(selection), ctx, rng.sample2D());
    float cosinePDF = saturate(dot(normal, s.wi)) / Pi;
    if (s.pdf <= 0 || cosinePDF <= 0 || s.dist <= EPS_TMin * 2) return 0;
    if (emissiveRange > 0 && s.dist >= emissiveRange) return 0;
    HitPayload blocker;
    if (BakeCastsShadow(selection) && ProbeTraceRay(origin, s.wi, s.dist * 0.9999f, rng, blocker)) return 0;
    wi = s.wi;
    float pdf = s.pdf * selectionPMF;
    float otherPDF = receiver ? .5f / Pi : cosinePDF;
#ifdef LIGHTMAP_GUIDE
    if (receiver && emitter && batch.first >= 64) otherPDF = GuidePDF(normal, s.wi);
#endif
    // Placement takes only the explicit light sample. The path tracer also
    // samples the emitter by cosine scattering and needs the MIS weight.
    float weight = emissiveRange > 0 ? 1 - s.dist / emissiveRange :
                   (emitter ? PowerHeuristic(1, pdf, 1, otherPDF) : 1);
    return s.Li * ((receiver ? 1.f : cosinePDF) * weight / pdf);
}

float3 ProbeDirect(float3 origin, float3 normal, inout PCG rng, float emissiveRange = 0)
{
    float3 wi;
    return SampleBakeLight(origin, normal, rng, emissiveRange, false, wi);
}

float3 ProbeDiffuseAlbedo(GSMaterial m, float2 uv)
{
    float3 albedo = m.baseColorFactor.rgb;
    if (m.baseColorTexture != ~0u)
        albedo *= MaterialSampleLevel(globalParams, m.baseColorTexture, m.baseColorUV, gTexSampler, uv, 0).rgb;
    float metal = m.metallicFactor;
    if (m.metallicRoughnessTexture != ~0u)
        metal *= MaterialSampleLevel(globalParams, m.metallicRoughnessTexture, m.metallicRoughnessUV, gTexSampler, uv, 0).b;
    return saturate(albedo) * (1 - saturate(metal));
}

float EmissionWeight(GSInstance inst, HitPayload hit, LightSampleContext prevCtx, float3 direction, float prevPdf)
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
    float selectionPMF = batch.lightBVH
        ? EvalLightSelectionPMF(prevCtx, kLightSelectionClusterBit | clusterIndex, false)
        : 1.0f / SourceCount();
    float pdf = selectionPMF * pmf * light.PDF_Li(prevCtx, direction, true);
    return PowerHeuristic(1, prevPdf, 1, pdf);
}
