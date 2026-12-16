import ICommon;
import IGPUScene;
import IBindless;
import IFlags;
import IMath;
import IBxDF;
#include "IRasterGrid.slang"
#include "RasterAmbient.h"


public static const float kScreenRadianceMax = 65504.0f;

public uniform UBO globalParams;
public Texture2D<float4> RT0;
public Texture2D<float4> RT1;
public Texture2D<float> depth;
public Texture2D<float> screenHiZ;
public Texture2D<float> ambientOcclusion;
public Texture2DArray<uint> probeGI;
public ByteAddressBuffer lights;
public Texture2D<float4> baseDiffuse;

public Texture2D<uint> instanceID;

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

// APV and lightmap views have already resolved ambient at visibility resolution,
// including the sky fallback on objects outside the bake.
public bool BaseIncludesAmbient()
{
    return globalParams.probeVolumes.count || (globalParams.dbgViewFlags & uint(ViewFlagsBits.RasterLightmap));
}

public float3 RasterDiffuseAmbient(uint2 pixel, float3 normal)
{
    if (globalParams.probeVolumes.count)
        return UnpackScreenDiffuse(probeGI.Load(int4(pixel, 0, 0)));
    return ambientOcclusion.Load(int3(pixel, 0)) * ScreenEnvironmentIrradiance(normal);
}

public void ScreenReflection(uint2 pixel, uint diffuseEnabled, out float2 live, out float sky)
{
    live = 0;
    sky = 1;
    if (globalParams.probeVolumes.count)
        UnpackScreenReflection(probeGI.Load(int4(pixel, diffuseEnabled, 0)), live, sky);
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

public float3 SurfaceDiffuse(int3 tap, Texture2D<float4> directDiffuse, bool separateDirect, bool includeBase)
{
    float3 diffuse = includeBase ? baseDiffuse.Load(tap).rgb : 0;
    if (separateDirect)
    {
        float4 packed = RT1.Load(tap);
        // With APV, baseDiffuse already includes the full-resolution ambient term.
        float3 lighting = 0;
        if (!BaseIncludesAmbient())
            lighting = RasterDiffuseAmbient(tap.xy, unpackUnitOctahedralSnorm(packed.xy * 2 - 1));
        uint2 sample;
        if (DirectTap(tap.xy, directDiffuse, sample))
            lighting += directDiffuse[sample].rgb;
        diffuse += ScreenDiffuseAlbedo(RT0.Load(tap), packed) * lighting;
    }
    return diffuse;
}
