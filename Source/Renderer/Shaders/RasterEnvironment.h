#pragma once
#include "ReflectionProbe.h"
import ITables;

SamplerState reflectionSampler;

bool RasterHasSkyMap(GSLight env)
{
    return globalParams.hasEnvMap && GSLightHasFlag(env, uint(GSLightFlagsBits.EnvironmentMap));
}

float3 RasterSkyIrradiance(GSLight env, float3 n)
{
    float3 tint = env.color * env.power;
    if (RasterHasSkyMap(env))
        tint *= SHIrradiance(globalParams.envSHCoeffs, n, radians(env.params.x));
    return tint;
}

float3 RasterReflection(GSLight env, float3 p, float3 mirror, float roughness, float2 live, float skyVisibility)
{
    float3 sky = env.color * env.power;
    if (RasterHasSkyMap(env))
    {
        float mip = ReflectionMipFromRoughness(roughness, globalParams.envMapPrefilteredMips);
        float3 dir = EnvRotateDirection(mirror, radians(env.params.x));
        sky *= globalParams.envRadianceScale * gTexturesCube[NonUniformResourceIndex(globalParams.envMapSpecularIndex)]
                   .SampleLevel(reflectionSampler, dir, mip).rgb;
    }
    return LocalReflection(live, p, mirror, mirror, roughness, false, reflectionSampler, sky * skyVisibility);
}
