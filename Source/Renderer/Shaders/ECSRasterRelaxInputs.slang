#include "IRasterRelax.slang"
import ISceneRay;

SamplerState environmentSampler;
RWTexture2D<float4> rawDiffuse;
RWTexture2D<float4> rawSpecular;
[[vk::image_format("rgb10_a2")]] RWTexture2D<float4> normalRoughness;
RWTexture2D<float> linearDepth;

float4 TraceGlossy(uint2 pixel, float3 p, float3 n, float3 v, float3 F0, float roughness)
{
    quat toLocal = quatRotateToZ(n);
    float3 wo = toLocal.rotate(v);
    PCG rng = PCG(pixel, globalParams.frameNumber, 1u);
    float alpha = max(roughness * roughness, 1e-5f);
    TrowbridgeReitzDistribution ggx = TrowbridgeReitzDistribution(alpha, alpha);
    float3 wm = ggx.EffectivelySmooth() ? float3(0, 0, 1) : ggx.Sample_wm(wo, rng.sample2D());
    float3 wi = reflect(-wo, wm);
    if (wi.z <= 0)
        return float4(0, 0, 0, NRD_FP16_MAX);

    float3 direction = toLocal.conjugate().rotate(wi);
    float3 incoming = ScreenEnvironmentRadiance(environmentSampler, direction);
    SceneRayHit hit;
    ScreenHit screen;
    if (TraceVisibleSurface(pixel, p, n, direction, pc.originBias, pc.maxDistance,
                            pc.depthTolerance, pc.screenFade, hit, screen))
    {
        int3 tap = int3(screen.pixel, 0);
        float3 diffuse = SurfaceDiffuse(tap, sampledDirectDiffuse, pc.directEnabled != 0);
        if (pc.diffuseEnabled != 0 && pc.diffuse.strength > 0)
        {
            float3 albedo = ScreenDiffuseAlbedo(RT0.Load(tap), RT1.Load(tap));
            if (any(albedo > EPS))
            {
                // One independent continuation includes GI in reflections without reading another thread's output.
                float3 ambient = RasterDiffuseAmbient(screen.pixel, screen.normal);
                float2 sample = rng.sample2D();
                float3 incident = TraceDiffusePath(pc.diffuse, screen.pixel, hit.position, screen.normal, ambient, sample, rng,
                                                   sampledDirectDiffuse, pc.directEnabled != 0).rgb;
                diffuse = ComposeDiffuse(pc.diffuse.strength, diffuse, albedo, incident, ambient);
            }
        }
        float3 specular = baseSpecular.Load(tap).rgb;
        if (pc.directEnabled != 0)
            specular += sampledDirectSpecular.Load(tap).rgb;
        incoming = lerp(incoming, diffuse + specular, screen.confidence);
    }

    // For GGX visible-normal sampling, f * cos / pdf simplifies to F * G2 / G1(wo).
    float3 throughput = SchlickFresnel(F0, float3(1), saturate(dot(wo, wm))) * ggx.G(wo, wi) / ggx.G1(wo);
    float3 signal = incoming * throughput / SpecularMaterialFactor(n, v, F0, roughness);
    return float4(signal, hit.valid ? hit.distance : NRD_FP16_MAX);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    if (any(pixel >= extent))
        return;
    float z = depth.Load(int3(pixel, 0));
    float4 material = RT0.Load(int3(pixel, 0));
    float4 packed = RT1.Load(int3(pixel, 0));
    float3 n = unpackUnitOctahedralSnorm(packed.xy * 2 - 1);
    float3 p = z > EPS ? ReconstructScreenPosition(pixel, z, float2(extent), globalParams.inverseViewProj) : 0;
    float viewZ = -mul(globalParams.view, float4(p, 1)).z;
    bool surface = z > EPS && viewZ > 0 && viewZ < kPTDenoisingRange;
    linearDepth[pixel] = surface ? viewZ : kPTDenoisingRange * 2;
    normalRoughness[pixel] = NRD_FrontEnd_PackNormalAndRoughness(n, material.a, 0);
    float3 v = normalize(globalParams.camPosition.xyz - p);
    float4 diff = 0, spec = 0;
    if (surface && dot(n, v) > 0)
    {
        int3 tap = int3(pixel, 0);
        float3 albedo = ScreenDiffuseAlbedo(material, packed);
        float3 F0 = lerp(float3(F0FromIor(1.5f)), material.rgb, packed.z);
        float3 specFactor = SpecularMaterialFactor(n, v, F0, material.a);
        bool traceDiffuse = pc.diffuseEnabled != 0 && pc.diffuse.strength > 0 && any(albedo > EPS);
        bool traceGlossy = pc.specularEnabled != 0 && ReflectionBlend(material.a) > 0 &&
                           (globalParams.dbgMaterialFlags & uint(MaterialFlagsBits.DbgDiffuseOnly)) == 0;
        if (traceDiffuse)
        {
            diff = TraceDiffuse(pc.diffuse, pixel, p, n, RasterDiffuseAmbient(pixel, n),
                                sampledDirectDiffuse, pc.directEnabled != 0);
            diff.rgb *= pc.diffuse.strength;
        }
        if (traceGlossy)
        {
            spec = TraceGlossy(pixel, p, n, v, F0, material.a);
            spec.rgb *= ReflectionBlend(material.a);
        }
        if (pc.directEnabled != 0)
        {
            float4 directD = sampledDirectDiffuse.Load(tap);
            float4 directS = sampledDirectSpecular.Load(tap);
            // Blend diffuse distances by energy. Glossy reprojection follows the reflected surface.
            float indirectY = dot(diff.rgb * albedo, float3(0.2126f, 0.7152f, 0.0722f));
            float directY = dot(directD.rgb, float3(0.2126f, 0.7152f, 0.0722f));
            diff.a = traceDiffuse ? lerp(diff.a, directD.a, min(0.5f, directY / max(indirectY + directY, EPS))) : directD.a;
            if (!traceGlossy)
                spec.a = directS.a;
            diff.rgb += directD.rgb / max(albedo, 1e-7f);
            spec.rgb += directS.rgb / specFactor;
        }
    }
    rawDiffuse[pixel] = RELAX_FrontEnd_PackRadianceAndHitDist(diff.rgb, diff.a, true);
    rawSpecular[pixel] = RELAX_FrontEnd_PackRadianceAndHitDist(spec.rgb, spec.a, true);
}
