import ICommon;
import IGPUScene;
import IBindless;
import IFlags;
import IMath;
import IBxDF;
import ISceneRay;
#include "IRasterGrid.slang"
#include "RasterAmbient.h"


public static const float kScreenRadianceMax = 65504.0f;

public uniform UBO globalParams;
public Texture2D<float4> RT0;
public Texture2D<float4> RT1;
public Texture2D<float> depth;
public Texture2D<float> screenHiZ;
public Texture2D<float4> ambientOcclusion;
public ByteAddressBuffer lights;
public Texture2D<float4> baseDiffuse;

public RaytracingAccelerationStructure scene;
public ByteAddressBuffer instances;
public ByteAddressBuffer materials;
public ByteAddressBuffer staticPrimitives;
public ByteAddressBuffer dynamicPrimitives;
public Texture2D<uint> instanceID;
public SamplerState materialSampler;

public float3 ScreenDiffuseAlbedo(float4 baseRoughness, float4 normalMetallic)
{
    // Match the diffuse environment term in ECSLighting (Lambertian screen-transport approximation).
    return saturate(baseRoughness.rgb) * (1.0f - saturate(normalMetallic.z));
}

public float3 ScreenEnvironmentIrradiance(float3 normal)
{
    if (globalParams.lights.count == 0u)
        return float3(0.0f);
    GSLight env = GSLoad<GSLight>(lights, globalParams.lights.offset);
    float3 tint = env.color * env.power;
    bool hasMap = globalParams.hasEnvMap != 0u &&
                  GSLightHasFlag(env, uint32_t(GSLightFlagsBits.EnvironmentMap));
    // SH coefficients already include the Lambertian convolution / pi, like ECSLighting.
    return hasMap ? SHIrradiance(globalParams.envSHCoeffs, normal, radians(env.params.x)) * tint : tint;
}

public float3 ScreenEnvironmentRadiance(SamplerState environmentSampler, float3 direction)
{
    if (globalParams.lights.count == 0u)
        return float3(0.0f);
    GSLight env = GSLoad<GSLight>(lights, globalParams.lights.offset);
    float3 tint = env.color * env.power;
    if (globalParams.hasEnvMap == 0u ||
        !GSLightHasFlag(env, uint32_t(GSLightFlagsBits.EnvironmentMap)))
        return tint;
    float azimuth = env.params.x * (Pi / 180.0f);
    return gTextures2D[NonUniformResourceIndex(globalParams.envMapTextureIndex)]
        .SampleLevel(environmentSampler, EnvMapDirToUV(direction, azimuth), 0.0f).rgb * tint;
}

public float3 RasterDiffuseAmbient(uint2 pixel, float3 normal)
{
    float4 ambient = ambientOcclusion.Load(int3(pixel, 0));
    float3 sky = ScreenEnvironmentIrradiance(normal);
    return RasterAmbientDiffuse(ambient, sky, globalParams.probeVolumes.count != 0);
}

public float ScreenSkyVisibility(uint2 pixel)
{
    if (!globalParams.probeVolumes.count) return 1;
    return RasterSkyVisibility(ambientOcclusion.Load(int3(pixel, 0)));
}

// A hit is projected in visibility pixels. Read direct light on its own grid only
// if the chosen tap still represents the hit surface.
public bool DirectTap(uint2 pixel, Texture2D<float4> direct, out uint2 tap)
{
    uint2 size;
    direct.GetDimensions(size.x, size.y);
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    tap = ((2u * pixel + 1u) * size) / (2u * extent);
    uint2 source = RasterSamplePixel(tap, extent, size);
    return instanceID[source] == instanceID[pixel] &&
           abs(screenHiZ[source] - screenHiZ[pixel]) <= .1f * screenHiZ[pixel];
}

public float3 SurfaceDiffuse(int3 tap, Texture2D<float4> directDiffuse, bool separateDirect)
{
    float3 diffuse = baseDiffuse.Load(tap).rgb;
    if (separateDirect)
    {
        float4 packed = RT1.Load(tap);
        float3 n = unpackUnitOctahedralSnorm(packed.xy * 2 - 1);
        diffuse += ScreenDiffuseAlbedo(RT0.Load(tap), packed) * RasterDiffuseAmbient(tap.xy, n);
        uint2 sample;
        if (DirectTap(tap.xy, directDiffuse, sample))
            diffuse += directDiffuse[sample].rgb;
    }
    return diffuse;
}

public bool TraceVisibleSurface(uint2 sourcePixel, float3 p, float3 n, float3 direction, float bias, float maxDistance,
                                float depthTolerance, float screenFade, out SceneRayHit hit, out ScreenHit screen)
{
    RayDesc ray;
    ray.Origin = OffsetRay(p + n * bias, n);
    ray.Direction = direction;
    ray.TMin = EPS_TMin;
    ray.TMax = maxDistance;
    hit = TraceSceneClosest(scene, ray, globalParams, instances, materials,
                            staticPrimitives, dynamicPrimitives, materialSampler, sourcePixel);
    return ProjectVisibleSceneHit(hit, direction, sourcePixel, globalParams, instanceID, screenHiZ, RT1,
                                  depthTolerance, screenFade, screen);
}

public float4 TraceDiffuse(RasterDiffuseSettings settings, uint2 pixel, float3 p, float3 n, float3 ambient,
                           Texture2D<float4> directDiffuse, bool separateDirect)
{
    PCG rng = PCG(pixel, globalParams.frameNumber, 0u);
    float4 signal = 0;
    for (uint i = 0; i < settings.samples; ++i)
    {
        float2 sample = rng.sample2D();
        sample.x = (i + sample.x) / float(settings.samples);
        float3 direction = quatRotateToZ(n).conjugate().rotate(SampleCosineHemisphere(sample));
        SceneRayHit hit;
        ScreenHit screen;
        float3 incident = ambient;
        if (TraceVisibleSurface(pixel, p, n, direction, settings.originBias, settings.maxDistance,
                                settings.depthTolerance, settings.screenFade, hit, screen))
            incident = lerp(ambient, SurfaceDiffuse(int3(screen.pixel, 0), directDiffuse, separateDirect), screen.confidence);
        signal += float4(incident, hit.valid ? min(hit.distance, kScreenRadianceMax) : kScreenRadianceMax);
    }
    return signal / float(settings.samples);
}
