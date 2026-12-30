// RealtimePT single scattering. Surface lighting, the main path and NRD
// never consume this view-dependent history.
#define SHARC_QUERY 1
#define PT_FULL_ENVIRONMENT 1
#include "IPathTracing.slang"
#include "ISharcIntegration.slang"
#define FOG_USE_TLAS 1
#include "IFogVolume.slang"
#include "IFroxelGrid.slang"
#include "IFroxelTemporal.slang"
import ISceneRay;

#ifndef FOG_AMBIENT
Texture3D<float4> previousGather;
RWTexture3D<float4> currentDirect, currentGather;
#endif

float3 FogLight(uint index, float pmf, float3 p, float3 dir, float g, uint skip, inout PCG rng)
{
    GSLight emitter = LoadSceneLight(index);
    if (globalParams.dbgViewFlags & uint(ViewFlagsBits.ForceRasterHardShadows))
        emitter = PunctualLight(emitter, p);
    LightLiSample sample = SampleAnalyticLight(emitter, LightSampleContext(p, float3(0), false), rng.sample2D());
    if (sample.pdf <= 0 || !any(sample.Li > 0)) return 0;
    if (GSLightHasFlag(emitter, uint(GSLightFlagsBits.UseShadow)) && sample.dist > 2*EPS_TMin &&
        TraceShadowRay(p, sample.wi, sample.dist-EPS_TMin, rng)) return 0;
    float tr = MarchFogTransmittance(p, sample.wi, sample.dist, skip);
    return sample.Li * (tr * FogPhase(dot(dir, sample.wi), g) / (sample.pdf * pmf));
}

float3 Direct(float3 p, float3 dir, float g, uint skip, inout PCG rng)
{
    // Lights are sorted by type. Find the finite range without scanning it.
    uint first = 1u + ExcludedSunCount();
    uint lo = first, hi = globalParams.lights.count;
    while (lo < hi)
    {
        uint mid = (lo + hi) >> 1;
        if (GSLightType(LoadSceneLight(mid)) == kGSLightTypeDirectional) lo = mid+1;
        else hi = mid;
    }
    float3 L = 0;
    if (lo > first)
    {
        uint n = lo-first;
        L += FogLight(first + min(uint(rng.sample()*n), n-1), 1.f/n, p, dir, g, skip, rng);
    }
    if (lo < globalParams.lights.count)
    {
        uint index;
        float pmf;
        uint root = globalParams.lightBVHAnalyticRoot;
        if (root == ~0u || !globalParams.lightBVHValid ||
            (kCompileOptions & uint(PTCompileOptionsBits.LightSamplerUniform)) != 0)
        {
            uint n = globalParams.lights.count-lo;
            index = lo + min(uint(rng.sample()*n),n-1);
            pmf = 1.f/n;
        }
        else if (!SampleFiniteLightSelection(root, LightSampleContext(p,float3(0),false), rng.sample(), index, pmf))
            return L;
        L += FogLight(index, pmf, p, dir, g, skip, rng);
    }
    return L;
}

#ifndef FOG_AMBIENT
float3 Gather(float3 p, float3 dir, float g, uint skip, uint2 pixel, inout PCG rng, out float3 diagnostic)
{
    float3 wi = SampleFogPhase(dir, g, rng.sample2D());
    RayDesc ray = {p, EPS_TMin, wi, INF};
    SceneRayHit hit = TraceSceneClosest(TLAS, ray, globalParams, gInstances, gMaterials, gPrimBuffer,
                                        gDynamicPrimBuffer, gTexSampler, pixel);
    float tr = MarchFogTransmittance(p, wi, hit.distance, skip);
    if (!hit.valid)
    {
        diagnostic = float3(0,0,1);
        // Directional lights have already been sampled by Direct().
        return tr * MakeEnvironmentLight(LoadSceneLight(0)).Le(wi);
    }

    GSInstance inst = LoadSceneInstance(hit.instance);
    HitState h;
    if (IsCurveInstance(hit.instance))
        h = GetCurveHitState(inst.resourceOffset, hit.primitive, hit.barycentrics, inst, p, wi, hit.distance);
    else
        h = GetHitState(inst.resourceOffset, hit.primitive, hit.barycentrics, inst, p, wi, hit.distance);
    GSMaterial m = LoadMaterial(inst.materialIndex);
    float3 base = m.baseColorFactor.rgb;
    if (m.baseColorTexture != ~0u)
        base *= MaterialSampleLevel(globalParams, m.baseColorTexture, m.baseColorUV, gTexSampler, h.uv, 0).rgb;
    float metallic = m.metallicFactor;
    if (m.metallicRoughnessTexture != ~0u)
        metallic *= MaterialSampleLevel(globalParams, m.metallicRoughnessTexture, m.metallicRoughnessUV,
                                        gTexSampler, h.uv, 0).b;
    bool diffuseOnly = (globalParams.dbgMaterialFlags & uint(MaterialFlagsBits.DbgDiffuseOnly)) != 0;
    if (globalParams.dbgMaterialFlags & uint(MaterialFlagsBits.DbgWhiteBaseColor)) base = 1;
    if (diffuseOnly) metallic = 0;
    float3 Le = EvaluateClusterEmission(hit.instance, h.uv, WorldToShadingLocal(h, -wi));
    if (globalParams.sharcEnabled != 0)
    {
        SharcHitData data;
        data.positionWorld = h.position;
        data.normalWorld = h.geometryNormal;
        data.emissive = 0;
        float3 f0 = lerp(float3(F0FromIor(max(1.f, m.ior))), base, metallic);
        data.materialDemodulation = SharcMaterialFactor(base, metallic, f0, diffuseOnly);
        float3 reflected;
        SharcParameters cache = MakeSharcParameters();
        uint level = HashGridGetLevel(h.position, cache.hashGridParameters);
        float radius = HashGridGetVoxelSize(level, cache.hashGridParameters);
        if (hit.distance > sqrt(3.f)*radius && SharcGetCachedRadiance(cache, data, reflected, false))
        {
            diagnostic = float3(0,1,0);
            return tr * (Le + reflected);
        }
    }
    // Diffuse one-sample fallback. SampleVisibleSceneLight already divided
    // by the selection and solid-angle PDFs. There is no BSDF continuation.
    diagnostic = float3(1,0,0);
    float3 n = dot(h.geometryNormal, wi) > 0 ? -h.geometryNormal : h.geometryNormal;
    LightLiSample light;
    if (SampleVisibleSceneLight(h.position, n, LightSampleContext(h.position,n), rng, light))
        Le += base * (1-metallic) * light.Li * (saturate(dot(light.wi,n)) / Pi);
    return tr * Le;
}
#endif

void ClearLighting(uint3 id, float3 emission, float sigma)
{
#ifndef FOG_AMBIENT
    if (pc.missSamples != 0) currentDirect[id] = currentGather[id] = 0;
#endif
    fogCells[id] = float4(pc.field.display >= 10 ? float3(0) : emission, sigma);
}

[shader("compute")]
[numthreads(4,4,4)]
void main(uint3 id : SV_DispatchThreadID)
{
    FroxelGrid grid = pc.field.grid;
    uint3 extent = uint3(grid.width, grid.height, grid.slices);
    if (any(id >= extent)) return;
    if (FroxelOccluded(id))
    {
        ClearLighting(id, 0, 0);
        return;
    }
    FroxelRay ray = GridRay((id.xy + .5f) / extent.xy);
    float a = FroxelEdge(grid,id.z), b = FroxelEdge(grid,id.z+1);
    float3 scatter = 0;
    PCG rng = PCG(id.xy,globalParams.frameNumber,id.z);
    float sigma = 0, total = 0;
    float3 emission = 0, factor = 0, scattering = 0;
    uint selected = 0;
    FogCandidates candidates = FogCandidates(ray.origin,ray.axis,a,b);
    uint i;
    while (candidates.next(i, true))
    {
        GSFogVolume v = LoadFog(i);
        float3 samplePosition;
        float s = FogCellExtinction(v,ray.origin,ray.axis,a,b,samplePosition);
        sigma += s;
        emission += s * v.emissionColor;
        // Select one medium for both direct and indirect estimates. All media
        // still contribute to extinction and emission, even at zero albedo.
        float3 c = s * v.albedo;
        scattering += c;
        float weight = dot(c,float3(.2126f,.7152f,.0722f));
        total += weight;
        if (weight > 0 && rng.sample()*total < weight)
        {
            factor = c/weight;
            scatter = samplePosition;
            selected = i;
        }
    }
    if (total <= 0)
    {
        ClearLighting(id, emission, sigma);
        return;
    }
    float3 uvw;
    float4 last;
    bool valid = ReprojectFroxel(ray, id.z, sigma, uvw, last);
    bool update = pc.field.lighting != 3 || !valid ||
                  ((id.x + 2*id.y + id.z + globalParams.frameNumber) & 3) == 0;
    uint count = valid ? 1u : max(1u, pc.missSamples);
    float3 freshDirect = 0, freshIndirect = 0, diagnostic = 0;
    if (!valid || pc.historyWeight < 1)
    {
        GSFogVolume medium = LoadFog(selected);
        uint skip = medium.selfShadowing != 0 ? ~0u : selected;
        for (uint k = 0; k < count; ++k)
        {
            FroxelLightSample sample = LightSampleInFroxel(id.xy, k);
            float3 p = sample.Position(medium, a, b, scatter);
            freshDirect += Direct(p, sample.direction, medium.anisotropy, skip, rng);
#ifndef FOG_AMBIENT
            if (update)
                freshIndirect += Gather(p, sample.direction, medium.anisotropy, skip, sample.pixel, rng, diagnostic);
#endif
        }
    }
    factor *= total / count;
#ifdef FOG_AMBIENT
    GSLight env = LoadSceneLight(0);
    float3 sky = env.color * env.power;
    if (globalParams.hasEnvMap && GSLightHasFlag(env,uint(GSLightFlagsBits.EnvironmentMap)))
        sky *= max(0, globalParams.envAverageColor);
    float3 direct = factor * freshDirect, indirect = scattering * sky;
    float3 source = emission + direct + indirect;
    if (pc.field.display == 10) source = direct;
    if (pc.field.display == 11) source = indirect;
    fogCells[id] = ResolveFroxelSource(float4(source, sigma), valid, last);
#else
    float4 history = 0;
    if (valid) history = previousGather.SampleLevel(fogSampler, uvw, 0);
    float age = history.a;
    // Blend extinction-weighted sources, including on interleaved reuse frames.
    float storedSigma = StoredFroxelExtinction(sigma);
    float scale = valid ? storedSigma / last.a : 0;
    float3 direct = last.rgb * scale;
    float3 indirect = history.rgb * scale;
    if (!valid || pc.historyWeight < 1)
    {
        float weight = min(pc.historyWeight, age / (age + 1));
        direct = lerp(factor * freshDirect, direct, weight);
        if (update)
        {
            indirect = lerp(factor * freshIndirect, indirect, weight);
            age = min(64.f, age + count);
        }
    }
    if (pc.missSamples != 0)
    {
        currentDirect[id] = min(float4(direct, storedSigma), 65504.f);
        currentGather[id] = min(float4(indirect, age), 65504.f);
    }
    float3 source = emission + direct + indirect;
    if (pc.field.display == 10) source = direct / sigma;
    if (pc.field.display == 11) source = indirect / sigma;
    if (pc.field.display == 12) source = diagnostic;
    if (pc.field.display == 13) source = valid ? float3(0, saturate(age / 16), 0) : float3(1, 0, 0);
    fogCells[id] = min(float4(source,storedSigma), 65504.f);
#endif
}
