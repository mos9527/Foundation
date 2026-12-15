import ICommon;
import IGPUScene;
import IMath;
import IScreenSpace;
import IFlags;
import ILight;
import IAnalyticLight;


uniform UBO globalParams;
ByteAddressBuffer lights;
Texture2D<float> sceneDepth;
#ifdef FOG_SCALED
#include "IFogSampling.slang"
RWTexture2D<float4> fogSignal;
#else
#include "IFogComposite.slang"
#endif
#if FOG_RT_SHADOWS
import ISceneRay;
RaytracingAccelerationStructure TLAS;
ByteAddressBuffer instances, materials, staticPrimitives, dynamicPrimitives;
SamplerState materialSampler;
#endif

#define FOG_USE_TLAS FOG_RT_SHADOWS
#include "IFogVolume.slang"

float LightTransmittance(float3 p, LightLiSample light, bool geometryShadows, uint2 pixel, uint skipVolume)
{
#if FOG_RT_SHADOWS
    if (geometryShadows && light.dist > 2 * EPS_TMin)
    {
        RayDesc ray = {p, EPS_TMin, light.wi, light.dist - EPS_TMin};
        if (TraceSceneClosest(TLAS, ray, globalParams, instances, materials, staticPrimitives,
                              dynamicPrimitives, materialSampler, pixel).valid)
            return 0;
    }
#endif
    float opticalDepth = 0;
    uint steps = max(1u, globalParams.fogShadowSteps);
    FogCandidates candidates = FogShadowCandidates(p, light.wi, light.dist, skipVolume);
    uint i;
    while (candidates.next(i))
    {
        if (i == skipVolume) continue;
        GSFogVolume v = LoadFog(i);
        float begin = 0, end = light.dist;
        if (!FogInterval(v, p, light.wi, begin, end)) continue;
        float ds = (end - begin) / steps;
        for (uint k = 0; k < steps; ++k)
            opticalDepth += v.densityScale * ds * FogDensity(v, p + (begin + (k + 0.5f)*ds)*light.wi);
    }
    return exp(-opticalDepth);
}

float3 IncidentLighting(float3 p, float3 dir, float g, float3 ambient, uint stepIndex, uint2 pixel,
                        uint skipVolume)
{
    float3 lighting = ambient;
    LightSampleContext ctx = LightSampleContext(p, float3(0), false);
    for (uint i = 1; i < globalParams.lights.count; ++i)
    {
        GSLight emitter = GSLoad<GSLight>(lights, globalParams.lights.offset + i);
#if FOG_RT_SHADOWS
        if ((globalParams.dbgViewFlags & uint(ViewFlagsBits.ForceRasterHardShadows)) != 0)
            emitter = PunctualLight(emitter, p);
#endif
        float2 u = frac((stepIndex + i) * float2(0.75487767f, 0.56984030f));
        LightLiSample light = SampleAnalyticLight(emitter, ctx, u);
        if (light.pdf <= 0 || !any(light.Li > 0)) continue;
        bool shadows = GSLightHasFlag(emitter, uint(GSLightFlagsBits.UseShadow));
        lighting += light.Li / light.pdf * FogPhase(dot(dir, light.wi), g) *
                    LightTransmittance(p, light, shadows, pixel, skipVolume);
    }
    return lighting;
}

float4 MarchFog(uint2 pixel, float2 size)
{
    float3 origin = globalParams.camPosition.xyz;
    float3 nearPoint = ReconstructScreenPosition(pixel, 1, size, globalParams.inverseViewProj);
    bool ortho = globalParams.cameraProjection == uint(CameraProjection::Orthographic);
    float3 dir = ortho ? globalParams.camDirection.xyz : normalize(nearPoint - origin);
    if (ortho) origin = nearPoint;
    float z = sceneDepth[pixel];
    float surfaceT = z > 0 ? length(ReconstructScreenPosition(pixel, z, size, globalParams.inverseViewProj) - origin) : INF;
    float begin = surfaceT, end = 0;
    if (surfaceT <= 0) return float4(0, 0, 0, 1);
    uint firstIndex = 0, candidateMask = 0;
    uint nextIndex = globalParams.volumes.count;
    FogCandidates candidates = FogCandidates(origin, dir, 0, surfaceT);
    uint index;
    while (candidates.next(index))
    {
        float a = 0, b = surfaceT;
        if (!FogInterval(LoadFog(index), origin, dir, a, b)) continue;
        begin = min(begin, a);
        end = max(end, b);
        if (candidateMask == 0) firstIndex = index;
        if (index - firstIndex < 32) candidateMask |= 1u << (index - firstIndex);
        else nextIndex = min(nextIndex, index);
    }
    if (end <= begin) return float4(0, 0, 0, 1);
    float3 ambient = 0;
    if (globalParams.lights.count > 0)
    {
        GSLight env = GSLoad<GSLight>(lights, globalParams.lights.offset);
        ambient = env.color * env.power;
        if (globalParams.hasEnvMap && GSLightHasFlag(env, uint(GSLightFlagsBits.EnvironmentMap)))
            ambient *= max(0, globalParams.envSHCoeffs[0] * 0.28209479f);
    }
    float tr = 1;
    float3 Lv = 0;
    uint steps = max(1u, globalParams.fogViewSteps);
    float ds = (end - begin) / steps;
    for (uint k = 0; k < steps && tr > 0.002f; ++k)
    {
        float3 p = origin + (begin + (k + 0.5f)*ds)*dir;
        float sigmaT = 0;
        float3 source = 0;
        // Reuse the first batch at every sample. Any overflow comes from the same
        // masked ray query, even when the visible volumes have widely separated IDs.
        FogCandidates contributors = FogCandidates(origin, dir, begin, end);
        contributors.base = firstIndex;
        contributors.mask = candidateMask;
        contributors.nextBase = nextIndex;
        uint i;
        while (contributors.next(i))
        {
            GSFogVolume v = LoadFog(i);
            float extinction = v.densityScale * FogDensity(v, p);
            if (extinction <= 0) continue;
            sigmaT += extinction;
            source += extinction * v.emissionColor;
            uint skipVolume = v.selfShadowing != 0 ? ~0u : i;
            source += extinction * v.albedo * IncidentLighting(p, dir, v.anisotropy, ambient, k, pixel, skipVolume);
        }
        if (sigmaT == 0) continue;
        float stepTr = exp(-sigmaT * ds);
        Lv += tr * (1 - stepTr) / sigmaT * source;
        tr *= stepTr;
    }
    return float4(Lv, tr);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 tracePixel : SV_DispatchThreadID)
{
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
#ifdef FOG_SCALED
    uint2 traceExtent;
    fogSignal.GetDimensions(traceExtent.x, traceExtent.y);
    if (any(tracePixel >= traceExtent)) return;
    uint2 pixel = FogSamplePixel(tracePixel, extent, traceExtent);
    fogSignal[tracePixel] = MarchFog(pixel, float2(extent));
#else
    if (any(tracePixel >= extent)) return;
    CompositeFog(tracePixel, MarchFog(tracePixel, float2(extent)));
#endif
}
