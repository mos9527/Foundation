// RealtimePT single scattering. Surface lighting, the main path and NRD
// never consume this view-dependent history.
#define SHARC_QUERY 1
#include "IPathTracing.slang"
#include "ISharcIntegration.slang"
#define FOG_USE_TLAS 1
#include "IFogVolume.slang"
#include "IFroxelGrid.slang"
import ISceneRay;

struct TracePush { FroxelPush field; uint historyValid; };
[[vk::push_constant]] TracePush pc;
RWTexture3D<float4> fogCells;
Texture3D<float4> previousDirect, previousGather;
RWTexture3D<float4> currentDirect, currentGather;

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
    uint lo = 1, hi = globalParams.lights.count;
    while (lo < hi)
    {
        uint mid = (lo + hi) >> 1;
        if (GSLightType(LoadSceneLight(mid)) == kGSLightTypeDirectional) lo = mid+1;
        else hi = mid;
    }
    float3 L = 0;
    if (lo > 1)
    {
        uint n = lo-1;
        L += FogLight(1 + min(uint(rng.sample()*n), n-1), 1.f/n, p, dir, g, skip, rng);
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

bool Reproject(float3 p, float3 dir, uint3 extent, out uint3 previous)
{
    previous = 0;
    if (!pc.historyValid) return false;
    float4 clip = mul(globalParams.previousViewProj, float4(p,1));
    if (clip.w <= 0) return false;
    float2 uv = (clip.xy / clip.w - globalParams.previousRasterJitterNDC) * float2(.5f,-.5f) + .5f;
    float z = FroxelOrtho() ? FroxelViewDepth(clip.z) : clip.w;
    if (!FroxelOrtho() && dot(dir,normalize(p-globalParams.sharcPreviousCameraPosition.xyz)) < .97f) return false;
    if (any(uv < 0) || any(uv >= 1) || z < FroxelEdge(pc.field.grid,0)) return false;
    previous = uint3(uv * extent.xy, FroxelLayer(pc.field.grid,z));
    return all(previous < extent);
}

[shader("compute")]
[numthreads(4,4,4)]
void main(uint3 id : SV_DispatchThreadID)
{
    FroxelGrid grid = pc.field.grid;
    uint3 extent = uint3(grid.width, grid.height, grid.slices);
    if (any(id >= extent)) return;
    float2 uv = (id.xy+.5f) / extent.xy;
    FroxelRay ray = GridRay(uv);
    float a = FroxelEdge(grid,id.z), b = FroxelEdge(grid,id.z+1);
    float3 p = ray.origin + ray.axis * (.5f * (a+b));
    float3 scatter = p;
    float3 dir = normalize(ray.axis);
    PCG rng = PCG(id.xy,globalParams.frameNumber,id.z);
    float sigma = 0, total = 0, g = 0;
    float3 emission = 0, factor = 0;
    uint skip = ~0u;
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
        float weight = dot(c,float3(.2126f,.7152f,.0722f));
        total += weight;
        if (weight > 0 && rng.sample()*total < weight)
        {
            factor = c/weight;
            scatter = samplePosition;
            g = v.anisotropy;
            skip = v.selfShadowing != 0 ? ~0u : i;
        }
    }
    if (total <= 0)
    {
        currentDirect[id] = currentGather[id] = 0;
        // Direct, indirect and history diagnostics exclude self-emission,
        // including in a purely emissive medium with zero scattering albedo.
        fogCells[id] = float4(pc.field.display >= 10 ? float3(0) : emission, sigma);
        return;
    }
    factor *= total/sigma;
    uint3 prior;
    bool valid = Reproject(p,dir,extent,prior);
    float4 last = valid ? previousDirect[prior] : float4(0);
    valid = valid && last.a > 0 && abs(last.a-sigma) < .25f*sigma;
    float4 history = valid ? previousGather[prior] : float4(0);
    float age = min(history.a, 15.f);
    bool frozen = valid && pc.historyValid == 2u;
    float3 direct = frozen ? last.rgb : factor * Direct(scatter,dir,g,skip,rng);
    direct = lerp(direct,last.rgb,min(age,7.f)/(min(age,7.f)+1));
    float3 diagnostic = 0;
    float3 indirect = history.rgb;
    if (frozen)
        age = history.a;
    else if (pc.field.lighting == 1)
    {
        GSLight env = LoadSceneLight(0);
        float3 sky = env.color * env.power;
        if (globalParams.hasEnvMap && GSLightHasFlag(env,uint(GSLightFlagsBits.EnvironmentMap)))
            sky *= max(0, globalParams.envSHCoeffs[0] * .28209479f);
        indirect = sky * factor;
        age++;
    }
    else if (pc.field.lighting == 2 || !valid || ((id.x + 2*id.y + id.z + globalParams.frameNumber) & 3) == 0)
    {
        uint2 pixel = uint2(uv * float2(globalParams.fbWidth,globalParams.fbHeight));
        float3 fresh = factor * Gather(scatter,dir,g,skip,pixel,rng,diagnostic);
        indirect = lerp(fresh, history.rgb, age / (age+1));
        age++;
    }
    currentDirect[id] = min(float4(direct,sigma), 65504.f);
    currentGather[id] = min(float4(indirect,age), 65504.f);
    float3 source = emission + sigma*(direct+indirect);
    if (pc.field.display == 10) source = direct;
    if (pc.field.display == 11) source = indirect;
    if (pc.field.display == 12) source = diagnostic;
    if (pc.field.display == 13) source = float3(!valid ? 1.f : 0.f,age/16,0);
    fogCells[id] = min(float4(source,sigma), 65504.f);
}
