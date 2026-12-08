#include "IRasterScreenLighting.slang"
import ISceneRay;

SamplerState environmentSampler;
RWTexture2D<float4> rawDiffuse;
RWTexture2D<float4> rawSpecular;
#ifdef RASTER_RELAX_GUIDES
#include "NRD.hlsli"
[[vk::image_format("rgb10_a2")]] RWTexture2D<float4> normalRoughness;
RWTexture2D<float> linearDepth;
#ifdef RASTER_SCALED
Texture2D<float2> fullMotion;
[[vk::image_format("rg16f")]] RWTexture2D<float2> reducedMotion;
#endif
#endif

float4 PackSignal(float4 signal)
{
    float3 rgb = all(isfinite(signal.rgb)) ? signal.rgb : float3(0);
    return clamp(float4(rgb, isfinite(signal.a) ? signal.a : 0), 0, kScreenRadianceMax);
}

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
        return float4(0, 0, 0, kScreenRadianceMax);

    float3 direction = toLocal.conjugate().rotate(wi);
    // Attenuate only the sky fallback. A trusted surface hit replaces it completely.
    float3 incoming = ScreenEnvironmentRadiance(environmentSampler, direction) * ScreenSkyVisibility(pixel);
    SceneRayHit hit;
    ScreenHit screen;
    if (TraceVisibleSurface(pixel, p, n, direction, pc.originBias, pc.maxDistance,
                            pc.depthTolerance, pc.screenFade, hit, screen))
    {
        int3 tap = int3(screen.pixel, 0);
        float3 diffuse = SurfaceDiffuse(tap, sampledDirectDiffuse, pc.directEnabled != 0);
        float3 specular = baseSpecular.Load(tap).rgb;
        uint2 directTap;
        if (pc.directEnabled != 0 && DirectTap(screen.pixel, sampledDirectSpecular, directTap))
            specular += sampledDirectSpecular[directTap].rgb;
        incoming = lerp(incoming, diffuse + specular, screen.confidence);
    }

    // For GGX visible-normal sampling, f * cos / pdf simplifies to F * G2 / G1(wo).
    float3 throughput = SchlickFresnel(F0, float3(1), saturate(dot(wo, wm))) * ggx.G(wo, wi) / ggx.G1(wo);
    return float4(incoming * throughput, hit.valid ? hit.distance : kScreenRadianceMax);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 tracePixel : SV_DispatchThreadID)
{
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
#ifdef RASTER_SCALED
    uint2 size;
    rawDiffuse.GetDimensions(size.x, size.y);
    if (any(tracePixel >= size)) return;
    uint2 pixel = RasterSamplePixel(tracePixel, extent, size);
#else
    uint2 pixel = tracePixel;
#endif
    if (any(pixel >= extent))
        return;
#if defined(RASTER_RELAX_GUIDES) && defined(RASTER_SCALED)
    reducedMotion[tracePixel] = fullMotion[pixel];
#endif
    float z = depth.Load(int3(pixel, 0));
    float4 material = RT0.Load(int3(pixel, 0));
    float4 packed = RT1.Load(int3(pixel, 0));
    float3 n = unpackUnitOctahedralSnorm(packed.xy * 2 - 1);
    float3 p = z > EPS ? ReconstructScreenPosition(pixel, z, float2(extent), globalParams.inverseViewProj) : 0;
    float viewZ = screenHiZ.Load(int3(pixel, 0));
    bool surface = z > EPS && viewZ > 0 && viewZ < kPTDenoisingRange;
#ifdef RASTER_RELAX_GUIDES
    linearDepth[tracePixel] = surface ? viewZ : kPTDenoisingRange * 2;
    normalRoughness[tracePixel] = NRD_FrontEnd_PackNormalAndRoughness(n, material.a, 0);
#endif
    float3 v = SurfaceToCamera(globalParams, p);
    float4 diff = 0, spec = 0;
    if (surface && dot(n, v) > 0)
    {
        float3 albedo = ScreenDiffuseAlbedo(material, packed);
        float3 F0 = lerp(float3(F0FromIor(1.5f)), material.rgb, packed.z);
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
            float4 directD = sampledDirectDiffuse[tracePixel];
            float4 directS = sampledDirectSpecular[tracePixel];
            // Blend diffuse distances by energy. Glossy reprojection follows the reflected surface.
            float indirectY = dot(diff.rgb * albedo, float3(0.2126f, 0.7152f, 0.0722f));
            float directY = dot(directD.rgb, float3(0.2126f, 0.7152f, 0.0722f));
            diff.a = traceDiffuse ? lerp(diff.a, directD.a, min(0.5f, directY / max(indirectY + directY, EPS))) : directD.a;
            if (!traceGlossy)
                spec.a = directD.a;
            diff.rgb += directD.rgb / max(albedo, 1e-7f);
            spec.rgb += directS.rgb;
        }
        if (traceGlossy || pc.directEnabled != 0)
            spec.rgb /= SpecularMaterialFactor(n, v, F0, material.a);
    }
    rawDiffuse[tracePixel] = PackSignal(diff);
    rawSpecular[tracePixel] = PackSignal(spec);
}
