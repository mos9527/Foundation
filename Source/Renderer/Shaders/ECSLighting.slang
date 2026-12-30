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
import IRasterMaterial;
import ITables;
#include "RasterAmbient.h"
#include "RasterColor.h"
#ifdef RASTER_PROBES
// Debug views have their own pipelines. This variant specializes the APV options instead.
static const uint flags = 0;
#else
[[SpecializationConstant]] int flags;
#endif

uniform UBO globalParams;
ByteAddressBuffer lights;
Texture2D<float4> RT0;
Texture2D<float4> RT1;
#ifndef RASTER_SPECULAR_ONLY
Texture2D<float4> RT2;
RWTexture2D<float4> diffuseOutput;
#endif
Texture2D<float> depth;
#ifdef RASTER_PROBES
#include "ProbeLighting.h"
import IGTAOUpsample;
Texture2D<float> ao;

float3 ProbeSampleOffset(uint2 pixel, float3 normal)
{
#ifndef PROBE_EXACT
    if (globalParams.probeNoiseRadius > 0)
    {
        // Share a disk sample per 2x2 quad, projected onto each pixel's tangent plane.
        // Keep per-pixel noise without TAA/FSR or on a history reset to avoid fixed blocks.
        uint frame = globalParams.rasterCoverageFrame;
        bool share = frame != 0 && globalParams.accumulatedFrames != 0;
        float2 p = float2(share ? pixel >> 1u : pixel);
        float2 u = frac(52.9829189 * frac(float2(dot(p, float2(.06711056, .00583715)),
                                                  dot(p, float2(-.00583715, .06711056)))));
        u = frac(u + (frame & 255u) * float2(.754877666, .569840291));
        float2 disk = SampleUniformDiskPolar(u);
        float3 t, b;
        CoordinateSystem(normal, t, b);
        return globalParams.probeNoiseRadius * (t * disk.x + b * disk.y);
    }
#endif
    return 0;
}

float ProbeAmbientVisibility(uint2 pixel, uint2 extent)
{
    uint aoMode = probeOptions & kProbeAOMask;
    if (aoMode == kProbeAOFull)
        return ao[pixel];
    if (aoMode == kProbeAOHalf)
    {
        // Match the R16_UNORM rounding of the standalone upsample.
        float visibility = UpsampleGTAO(ao, probeSampler, pixel, extent);
        return round(visibility * 65535.0f) / 65535.0f;
    }
    return 1;
}

static const bool kDeferredDirect = (probeOptions & kProbeDeferredDirect) != 0;
#ifdef RASTER_PROBE_GI
RWTexture2DArray<uint> probeGI;
#endif
#else
static const bool kDeferredDirect = (flags & uint(ViewFlagsBits.EnableRasterRTShadows)) != 0;
#ifndef RASTER_BASE_ONLY
Texture2D<float> ambientOcclusion;
Texture2D<uint> instanceID;
ByteAddressBuffer instances;
#endif
#endif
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

#ifdef RASTER_FOG
#include "IFroxelGrid.slang"
#include "IFroxelFog.slang"
[[vk::push_constant]] FroxelGrid fogGrid;
#endif

void StoreLighting(uint2 pixel, float depthValue, float3 diffuse, float3 specular)
{
#ifdef RASTER_FOG
    float4 fog = FogAtDepth(fogGrid, FroxelUV(pixel + .5f), FroxelViewDepth(depthValue));
    diffuse = fog.rgb + fog.a * diffuse;
    specular *= fog.a;
#endif
    StoreDiffuse(pixel, diffuse);
    specularOutput[pixel] = float4(LimitRasterColor(specular, globalParams.rasterPackedHDR), 1);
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

#include "RasterEnvironment.h"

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
    // Slot zero is the environment. An environment-only view has no analytic lights to bin.
    const uint bakedOnly = uint(ViewFlagsBits.LightmapUnlit) | uint(ViewFlagsBits.LightmapLightingOnly);
    bool evaluateDirect = !kDeferredDirect && !(flags & bakedOnly) && globalParams.lights.count > 1u;
    if (showLightTiles || (evaluateDirect && UseLightTiles() && (flags & bypassLightingFlags) == 0))
        CullLights(groupIndex, hasSurface && !RasterUnlit(color1), p);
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
            envLight = Le * globalParams.envRadianceScale * EnvLightTint();
        }
        StoreLighting(tid, ndcDepth, 0, envLight);
        return;
    }

    float3 normalWS = unpackUnitOctahedralSnorm(color1.xy * 2.0f - 1.0f);

    float metallic = color1.z;
    float roughness = color0.w;
    float3 emissive = color2.xyz;
    if (RasterUnlit(color1) && !(flags & (uint(ViewFlagsBits.BaseColor) | uint(ViewFlagsBits.Normal) |
                                         uint(ViewFlagsBits.Position))))
    {
#ifdef RASTER_REFLECTIONS
        environmentSpecularOutput[tid] = 0;
#endif
        StoreLighting(tid, ndcDepth, emissive, 0);
        return;
    }
    bool receiver = false, fullReceiver = false;
#if !defined(RASTER_BASE_ONLY) && !defined(RASTER_PROBES)
    if (flags & uint(ViewFlagsBits.RasterLightmap))
    {
        receiver = LightmapReceiver(flags, GSLoad<GSInstance>(instances, globalParams.instances.offset + instanceID[tid]));
        if (flags & bakedOnly)
        {
            StoreDiffuse(tid, receiver ? emissive : baseColor + emissive);
            specularOutput[tid] = float4(0, 0, 0, 1);
            return;
        }
        fullReceiver = receiver && !(flags & uint(ViewFlagsBits.LightmapIndirectOnly));
    }
#endif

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

        float3 R = reflect(-v, normalWS);
        float2 live = 0;
        float skyVisibility = 1;
        bool diffuseOnly = (globalParams.dbgMaterialFlags & uint32_t(MaterialFlagsBits.DbgDiffuseOnly)) != 0u;
#ifdef RASTER_PROBES
        float aoValue = ProbeAmbientVisibility(tid, uint2(globalParams.fbWidth, globalParams.fbHeight));
        float4 local = EvaluateProbeSurface(p, normalWS, R, color0, metallic, aoValue, live,
                                           ProbeSampleOffset(tid, normalWS));
        skyVisibility = 1 + min(local.a, 0);
#endif
        GSLight env = GSLoad<GSLight>(lights, globalParams.lights.offset);
#ifndef RASTER_BASE_ONLY
#ifdef RASTER_PROBES
        float3 ambient = local.rgb;
        if (local.a > 0)
            ambient += local.a * RasterSkyIrradiance(env, normalWS);
#ifdef RASTER_PROBE_GI
        bool writeDiffuse = (probeOptions & kProbeScreenDiffuse) != 0;
        if (writeDiffuse)
            probeGI[uint3(tid, 0)] = PackScreenDiffuse(ambient);
        if (probeOptions & kProbeScreenSpecular)
            probeGI[uint3(tid, uint(writeDiffuse))] = PackScreenReflection(live, skyVisibility);
#endif
#else
        float3 ambient = receiver ? 0 : ambientOcclusion.Load(uint3(tid, 0)) * RasterSkyIrradiance(env, normalWS);
#endif
        Ld += baseColor * (1.0f - metallic) * ambient;
#endif
        float3 environmentSpecular = 0;
        if (!diffuseOnly) {
            float NoV = clamp(dot(normalWS, v), 0.0f, 1.0f);
            float3 F0 = lerp(float3(F0FromIor(1.5f)), baseColor, metallic);
            float2 lutE = SampleGGXLutE(globalParams.ggxLutEIndex, NoV, roughness);
            float3 F = F0 * lutE.x + (1.0f - F0) * lutE.y;
            // Composition subtracts this same attenuated term when replacing it with a glossy trace.
            environmentSpecular = RasterReflection(env, p, R, roughness, live, skyVisibility) * F;
            Ls += environmentSpecular;
        }

#ifdef RASTER_REFLECTIONS
        environmentSpecularOutput[tid] = float4(LimitRasterColor(environmentSpecular, globalParams.rasterPackedHDR), 1.0f);
#endif
#ifndef RASTER_BASE_ONLY
        if (evaluateDirect)
        {
            DirectLighting light = EvaluateDirect(tid, p, normalWS, v, baseColor, metallic, roughness, diffuseOnly, fullReceiver);
            Ld += light.diffuse;
            Ls += light.specular;
        }
#endif
        Ld += emissive;

        StoreLighting(tid, ndcDepth, Ld, Ls);
    }
}
