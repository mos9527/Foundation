#if FOG_RT_SHADOWS
import ISceneRay;
RaytracingAccelerationStructure TLAS;
ByteAddressBuffer instances, materials, staticPrimitives, dynamicPrimitives;
SamplerState materialSampler;
#endif

#define FOG_USE_TLAS FOG_RT_SHADOWS
#include "IFogVolume.slang"
#include "Froxel.h"

float LightTransmittance(float3 p, LightLiSample light, bool geometryShadows, uint2 pixel, uint skipVolume)
{
    float visibility = 1;
#if FOG_RT_SHADOWS
    if (geometryShadows && light.dist > 2 * EPS_TMin)
    {
        RayDesc ray = {p, EPS_TMin, light.wi, light.dist - EPS_TMin};
        visibility = RasterShadowVisibility(TLAS, globalParams, instances, materials, staticPrimitives,
                                            dynamicPrimitives, materialSampler, pixel, ray);
        if (visibility == 0) return 0;
    }
#endif
    return visibility * MarchFogTransmittance(p, light.wi, light.dist, skipVolume);
}

float3 IncidentLighting(float3 p, float3 dir, float g, float3 ambient, uint stepIndex, uint2 pixel,
                        uint skipVolume, RasterFogLights mode = RasterFogLights::All, float localU = 0)
{
    float3 lighting = ambient;
    LightSampleContext ctx = LightSampleContext(p, float3(0), false);
    bool sunOnly = mode == RasterFogLights::SunOnly;
    uint first = sunOnly ? globalParams.rasterMainLight : 1u;
    if (first == 0) return ambient;
    uint end = sunOnly ? first + 1 : globalParams.lights.count;
    for (uint slot = first; slot < end; ++slot)
    {
        uint i = slot;
        GSLight emitter = GSLoad<GSLight>(lights, globalParams.lights.offset + i);
        bool directional = GSLightType(emitter) == kGSLightTypeDirectional;
        if (sunOnly && !directional) break;
        float pmf = 1;
        // The first local ends the directional prefix. A lone local needs no traversal.
        if (mode == RasterFogLights::SampleOneLocal && !directional && slot + 1 < end)
        {
#ifdef FOG_LIGHT_BVH
            uint root = globalParams.lightBVHAnalyticRoot;
            if (globalParams.lightBVHValid && root != ~0u)
            {
                // A zero-importance branch is a null draw. Retrying it uniformly
                // would add energy to the other branches.
                if (!SampleFiniteLightSelection(root, ctx, localU, i, pmf)) break;
            }
            else
#endif
            {
                uint count = end - slot;
                i = slot + min(uint(localU * count), count - 1);
                pmf = 1.f / count;
            }
            emitter = GSLoad<GSLight>(lights, globalParams.lights.offset + i);
            end = slot + 1;
        }
#if FOG_RT_SHADOWS
        emitter = RasterLightForView(emitter, i == globalParams.rasterMainLight, p, globalParams.dbgViewFlags);
#endif
        float2 u = frac((stepIndex + i) * float2(0.75487767f, 0.56984030f));
        LightLiSample light = SampleAnalyticLight(emitter, ctx, u);
        if (light.pdf <= 0 || !any(light.Li > 0)) continue;
        bool shadows = GSLightHasFlag(emitter, uint(GSLightFlagsBits.UseShadow));
        lighting += light.Li / (light.pdf * pmf) * FogPhase(dot(dir, light.wi), g) *
                    LightTransmittance(p, light, shadows, pixel, skipVolume);
    }
    return lighting;
}

float3 FogAmbient()
{
    float3 ambient = 0;
    if (globalParams.lights.count > 0)
    {
        GSLight env = GSLoad<GSLight>(lights, globalParams.lights.offset);
        ambient = env.color * env.power;
        if (globalParams.hasEnvMap && GSLightHasFlag(env, uint(GSLightFlagsBits.EnvironmentMap)))
            ambient *= max(0, globalParams.envSHCoeffs[0] * 0.28209479f);
    }
    return ambient;
}
