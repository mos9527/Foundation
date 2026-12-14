import IGPUScene;
import IBindless;
import ICommon;
import IBxDF;
import IBSDF;
import IFlags;
import IMath;
import IScreenSpace;
import ILight;
import IAnalyticLight;
import ISceneRay;
import ITables;
#include "RasterAmbient.h"
#include "RasterColor.h"
[[SpecializationConstant]] int flags;

uniform UBO globalParams;
ByteAddressBuffer lights;
Texture2D<float4> RT0;
Texture2D<float4> RT1;
#ifndef RASTER_SPECULAR_ONLY
Texture2D<float4> RT2;
RWTexture2D<float4> diffuseOutput;
#endif
Texture2D<float> depth;
Texture2D<float4> ambientOcclusion;
RWTexture2D<float4> specularOutput;
#ifndef RASTER_BASE_ONLY
#define RASTER_RT_SHADOWS 0
#include "IRasterLights.slang"
#else
static const uint kTileWidth = 16;
#endif
#ifdef RASTER_REFLECTIONS
RWTexture2D<float4> environmentSpecularOutput;
#endif

void StoreDiffuse(uint2 pixel, float3 diffuse)
{
#ifndef RASTER_SPECULAR_ONLY
    diffuseOutput[pixel] = float4(LimitRasterColor(diffuse, globalParams.rasterPackedHDR), 1);
#endif
}

float EnvLightAzimuth()
{
    return GSLoad<GSLight>(lights, globalParams.lights.offset).params.x / 180.0f * Pi;
}

float3 EnvLightTint()
{
    GSLight gl = GSLoad<GSLight>(lights, globalParams.lights.offset);
    return gl.color * gl.power;
}

#include "ReflectionProbe.h"
SamplerState reflectionSampler;

[shader("compute")]
[numthreads(kTileWidth, kTileWidth, 1)]
void main(uint2 tid: SV_DispatchThreadID, uint groupIndex: SV_GroupIndex) {
    bool validPixel = tid.x < globalParams.fbWidth && tid.y < globalParams.fbHeight;
    float4 color0 = 0.0f;
    float4 color1 = 0.0f;
    float4 color2 = 0.0f;
    float ndcDepth = 0.0f;
    if (validPixel) {
        color0 = RT0.Load(uint3(tid,0));
        color1 = RT1.Load(uint3(tid,0));
#ifndef RASTER_SPECULAR_ONLY
        color2 = RT2.Load(uint3(tid,0));
#endif
        ndcDepth = depth.Load(uint3(tid,0));
    }

    bool hasSurface = validPixel && ndcDepth > EPS;
    float3 p = 0.0f;
    if (hasSurface)
        p = ReconstructScreenPosition(tid, ndcDepth, float2(globalParams.fbWidth, globalParams.fbHeight),
                                      globalParams.inverseViewProj);

#ifndef RASTER_BASE_ONLY
    const uint bypassLightingFlags = uint32_t(ViewFlagsBits.BaseColor) | uint32_t(ViewFlagsBits.Meshlet) |
                                     uint32_t(ViewFlagsBits.TextureLOD) | uint32_t(ViewFlagsBits.Normal) |
                                     uint32_t(ViewFlagsBits.Position);
    bool showLightTiles = (flags & uint32_t(ViewFlagsBits.LightTiles)) != 0;
    if (showLightTiles || (flags & bypassLightingFlags) == 0)
        CullLights(groupIndex, hasSurface, p);
    if (!validPixel) return;
    if (showLightTiles) {
        float load = saturate(log2(float(tileLightCount) + 1.0f) / log2(float(kTileLightCapacity) + 1.0f));
        float3 tileColor = lerp(float3(0.0f, 0.08f, 0.35f), float3(0.0f, 1.0f, 0.15f),
                                saturate(load * 2.0f));
        tileColor = lerp(tileColor, float3(1.0f, 0.05f, 0.0f), saturate(load * 2.0f - 1.0f));
        if (tileLightOverflow != 0u)
            tileColor = float3(1.0f, 0.0f, 1.0f);
        if ((tid.x & (kTileWidth - 1u)) == 0u || (tid.y & (kTileWidth - 1u)) == 0u)
            tileColor *= 0.2f;
        StoreDiffuse(tid, tileColor);
        specularOutput[tid] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        return;
    }

#else
    if (!validPixel) return;
#endif
    float3 baseColor = color0.xyz;
    if (ndcDepth <= EPS) {
        StoreDiffuse(tid, 0);
        float3 envLight = EnvLightTint();
        if (globalParams.hasEnvMap != 0u &&
            GSLightHasFlag(GSLoad<GSLight>(lights, globalParams.lights.offset), uint32_t(GSLightFlagsBits.EnvironmentMap))) {
            float2 uvNdc = (tid.xy + 0.5f) / float2(globalParams.fbWidth, globalParams.fbHeight);
            float4 ndcFar = float4(uvNdc.x * 2.0f - 1.0f, 1.0f - uvNdc.y * 2.0f, 1.0f, 1.0f);
            float4 wsFar = mul(globalParams.inverseViewProj, ndcFar);
            float3 dir = -SurfaceToCamera(globalParams, wsFar.xyz / wsFar.w);
            float azimuth = EnvLightAzimuth();
            float3 Le = gTextures2D[NonUniformResourceIndex(globalParams.envMapTextureIndex)]
                           .SampleLevel(gLutSampler, EnvMapDirToUV(dir, azimuth), 0).xyz;
            envLight = Le * EnvLightTint();
        }
        specularOutput[tid] = float4(LimitRasterColor(envLight, globalParams.rasterPackedHDR), 1.0f);
        return;
    }

    float3 normalWS = unpackUnitOctahedralSnorm(color1.xy * 2.0f - 1.0f);

    float metallic = color1.z;
    float roughness = color0.w;
    float3 emissive = color2.xyz;

    if ((flags & (uint32_t(ViewFlagsBits.BaseColor) | uint32_t(ViewFlagsBits.Meshlet) |
                  uint32_t(ViewFlagsBits.TextureLOD))) != 0) {
        // Meshlet and Texture LOD are passed down to GBuffer RT0.
        StoreDiffuse(tid, baseColor);
        specularOutput[tid] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        return;
    } else if ((flags & uint32_t(ViewFlagsBits.Normal)) != 0) {
        StoreDiffuse(tid, normalWS * 0.5f + 0.5f);
        specularOutput[tid] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        return;
    } else if ((flags & uint32_t(ViewFlagsBits.Position)) != 0) {
        StoreDiffuse(tid, p);
        specularOutput[tid] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        return;
    } else {
        float3 v = SurfaceToCamera(globalParams, p);

        float3 Ld = 0;
        float3 Ls = 0;

        float4 ambient = 0;
        bool hasProbes = globalParams.probeVolumes.count != 0;
        bool diffuseOnly = (globalParams.dbgMaterialFlags & uint32_t(MaterialFlagsBits.DbgDiffuseOnly)) != 0u;
#ifndef RASTER_BASE_ONLY
        DirectLighting light = EvaluateDirect(tid, p, normalWS, v, baseColor, metallic, roughness, diffuseOnly);
        Ld = light.diffuse;
        Ls = light.specular;
#endif
        float3 envTint = EnvLightTint();
        bool envHasEnvMap = globalParams.hasEnvMap != 0u &&
            GSLightHasFlag(GSLoad<GSLight>(lights, globalParams.lights.offset), uint32_t(GSLightFlagsBits.EnvironmentMap));
#ifndef RASTER_BASE_ONLY
        // With deferred RT, composition applies current GTAO to the diffuse environment.
        float3 diffuseAlbedo = baseColor * (1.0f - metallic);
        ambient = ambientOcclusion.Load(uint3(tid, 0));
        float3 sky = envHasEnvMap ? SHIrradiance(globalParams.envSHCoeffs, normalWS, EnvLightAzimuth()) * envTint : envTint;
        Ld += diffuseAlbedo * RasterAmbientDiffuse(ambient, sky, hasProbes);
#else
        if (hasProbes)
            ambient = ambientOcclusion.Load(uint3(tid, 0));
#endif
        float3 environmentSpecular = 0;
        if (!diffuseOnly) {
            float NoV = clamp(dot(normalWS, v), 0.0f, 1.0f);
            float3 F0 = lerp(float3(F0FromIor(1.5f)), baseColor, metallic);
            float2 lutE = SampleGGXLutE(globalParams.ggxLutEIndex, NoV, roughness);
            float3 F = F0 * lutE.x + (1.0f - F0) * lutE.y;
            float3 R = reflect(-v, normalWS);
            if (envHasEnvMap) {
                float mip = ReflectionMipFromRoughness(roughness, globalParams.envMapPrefilteredMips);
                float azimuth = EnvLightAzimuth();
                float3 prefiltered = gTextures2D[NonUniformResourceIndex(globalParams.envMapTextureIndex)]
                                         .SampleLevel(gLutSampler, EnvMapDirToUV(R, azimuth), mip).xyz;
                environmentSpecular = prefiltered * envTint;
            } else
                environmentSpecular = envTint;
            // Composition subtracts this same attenuated term when replacing it with a glossy trace.
            environmentSpecular *= RasterSkyVisibility(ambient);
            environmentSpecular = LocalReflection(tid, p, R, R, roughness, false, reflectionSampler, environmentSpecular) * F;
            Ls += environmentSpecular;
        }

#ifdef RASTER_REFLECTIONS
        environmentSpecularOutput[tid] = float4(LimitRasterColor(environmentSpecular, globalParams.rasterPackedHDR), 1.0f);
#endif
        Ld += emissive;

        StoreDiffuse(tid, Ld);
        specularOutput[tid] = float4(LimitRasterColor(Ls, globalParams.rasterPackedHDR), 1.0f);
    }
}
