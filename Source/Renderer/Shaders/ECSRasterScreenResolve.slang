#include "IRasterScreenLighting.slang"

[[SpecializationConstant]] uint resolveMode;
SamplerState environmentSampler;
#include "ReflectionProbe.h"

float3 ScreenEnvironmentRadiance(float3 direction)
{
    if (globalParams.lights.count == 0u)
        return float3(0.0f);
    GSLight env = GSLoad<GSLight>(lights, globalParams.lights.offset);
    float3 tint = env.color * env.power;
    if (globalParams.hasEnvMap == 0u ||
        !GSLightHasFlag(env, uint32_t(GSLightFlagsBits.EnvironmentMap)))
        return tint;
    float azimuth = env.params.x * (Pi / 180.0f);
    return gTexturesCube[NonUniformResourceIndex(globalParams.envMapSpecularIndex)]
        .SampleLevel(environmentSampler, EnvRotateDirection(direction, azimuth), 0.0f).rgb * globalParams.envRadianceScale * tint;
}
// The first output carries diffuse for a pair, or the sole active indirect signal.
RWTexture2D<float4> rawSignal;
#ifndef RASTER_SINGLE_SIGNAL
RWTexture2D<float4> rawSpecular;
#endif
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

Texture2DArray<uint> hitPixels;

bool ReadHit(uint2 tap, uint layer, float3 origin, float screenFade,
             out uint2 pixel, out float confidence, out float distance, out bool includeBase)
{
    uint encoded = hitPixels.Load(int4(tap, layer, 0));
    distance = kScreenRadianceMax;
    if (encoded == ~0u) return false;
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    pixel = uint2(encoded % extent.x, encoded / extent.x);
    float2 uv = (float2(pixel) + .5f) / extent;
    float2 edge = min(uv, 1 - uv);
    confidence = screenFade > 0 ? saturate(min(edge.x, edge.y) / screenFade) : 1;
    float hitDepth = depth[pixel];
    includeBase = !pc.baseIsEmissive || hitDepth > EPS;
    float3 p = ReconstructScreenPosition(pixel, hitDepth, extent, globalParams.inverseViewProj);
    distance = min(length(p - origin), kScreenRadianceMax);
    return true;
}

float4 ResolveDiffuse(uint2 tap, float3 p, float3 ambient)
{
    float4 signal = 0;
    for (uint i = 0; i < pc.diffuse.samples; ++i)
    {
        uint2 pixel;
        float confidence, distance;
        bool includeBase;
        float3 incident = ambient;
        if (ReadHit(tap, i, p, pc.diffuse.screenFade, pixel, confidence, distance, includeBase))
            incident = lerp(ambient, SurfaceDiffuse(int3(pixel, 0), sampledDirectDiffuse, pc.directMode,
                                                   includeBase), confidence);
        signal += float4(incident, distance);
    }
    return signal / float(pc.diffuse.samples);
}

float4 ResolveGlossy(uint2 tap, uint2 pixel, float3 p, float3 n, float3 v, float3 F0, float roughness, bool useHit)
{
    float3 direction, throughput;
    if (!SampleGlossy(pixel, n, v, roughness, F0, direction, throughput))
        return float4(0, 0, 0, kScreenRadianceMax);
    float2 live;
    float sky;
    ScreenReflection(pixel, pc.diffuseEnabled, live, sky);
    float3 incoming = ScreenEnvironmentRadiance(direction) * sky;
    incoming = LocalReflection(live, p, direction, reflect(-v, n), roughness, true, environmentSampler, incoming);
    if (!useHit)
        return float4(incoming * throughput, kScreenRadianceMax);
    uint2 hit;
    float confidence, distance;
    bool includeBase;
    uint layer = pc.diffuseEnabled != 0 ? pc.diffuse.samples : 0;
    if (ReadHit(tap, layer, p, pc.screenFade, hit, confidence, distance, includeBase))
    {
        float3 diffuse = SurfaceDiffuse(int3(hit, 0), sampledDirectDiffuse, pc.directMode, includeBase);
        float3 specular = baseSpecular[hit].rgb;
        uint2 directTap;
        if (pc.directMode == kRasterDirectReconstructed)
            specular += sampledDirectSpecular[hit].rgb;
        else if (pc.directMode != 0 && DirectTap(hit, sampledDirectSpecular, directTap))
            specular += sampledDirectSpecular[directTap].rgb;
        incoming = lerp(incoming, diffuse + specular, confidence);
    }
    return float4(incoming * throughput, distance);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 tracePixel : SV_DispatchThreadID)
{
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
#ifdef RASTER_SCALED
    uint2 size;
    rawSignal.GetDimensions(size.x, size.y);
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
    bool surface = z > EPS && !RasterUnlit(packed) && viewZ > 0 && viewZ < kPTDenoisingRange;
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
        if (resolveMode == kRasterResolveMerge)
        {
            // These inputs contain demodulated GI at its native resolution.
            if (UpsampleSignals(baseDiffuse, baseSpecular, pixel, viewZ, n, material.a,
                                pc.specularEnabled != 0, diff, spec))
            {
                if (traceGlossy) spec.rgb *= SpecularMaterialFactor(n, v, F0, material.a);
            }
            else
            {
                if (traceDiffuse) diff = float4(pc.diffuse.strength * RasterDiffuseAmbient(pixel, n), kScreenRadianceMax);
                if (traceGlossy)
                {
                    spec = ResolveGlossy(tracePixel, pixel, p, n, v, F0, material.a, false);
                    spec.rgb *= ReflectionBlend(material.a);
                }
            }
        }
        else
        {
            if (traceDiffuse)
            {
                diff = ResolveDiffuse(tracePixel, p, RasterDiffuseAmbient(pixel, n));
                diff.rgb *= pc.diffuse.strength;
            }
            if (traceGlossy)
            {
                spec = ResolveGlossy(tracePixel, pixel, p, n, v, F0, material.a, true);
                spec.rgb *= ReflectionBlend(material.a);
            }
        }
        bool combineDirect = pc.directMode == kRasterDirectRaw && resolveMode != kRasterResolveIndirect;
        if (combineDirect)
        {
            float4 directD, directS;
            if (resolveMode == kRasterResolveUpsampleDirect)
                UpsampleSignals(sampledDirectDiffuse, sampledDirectSpecular, pixel, viewZ, n, material.a,
                                false, directD, directS);
            else
            {
                directD = sampledDirectDiffuse[tracePixel];
                directS = sampledDirectSpecular[tracePixel];
            }
            // Blend diffuse distances by energy. Glossy reprojection follows the reflected surface.
            float indirectY = dot(diff.rgb * albedo, float3(0.2126f, 0.7152f, 0.0722f));
            float directY = dot(directD.rgb * albedo, float3(0.2126f, 0.7152f, 0.0722f));
            diff.a = traceDiffuse ? lerp(diff.a, directD.a, min(0.5f, directY / max(indirectY + directY, EPS))) : directD.a;
            if (!traceGlossy)
                spec.a = directD.a;
            diff.rgb += directD.rgb;
            spec.rgb += directS.rgb;
        }
        if (traceGlossy || combineDirect)
            spec.rgb /= SpecularMaterialFactor(n, v, F0, material.a);
    }
#ifdef RASTER_SINGLE_SIGNAL
    rawSignal[tracePixel] = PackSignal(pc.diffuseEnabled != 0 ? diff : spec);
#else
    rawSignal[tracePixel] = PackSignal(diff);
    rawSpecular[tracePixel] = PackSignal(spec);
#endif
}
