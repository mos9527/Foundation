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
uniform UBO globalParams;
ByteAddressBuffer lights;
Texture2D<float4> RT0;
Texture2D<float4> RT1;
Texture2D<uint> instanceID;
Texture2D<float> depth;
RWTexture2D<float4> diffuseOutput;
RWTexture2D<float4> specularOutput;
RaytracingAccelerationStructure scene;
ByteAddressBuffer instances;
ByteAddressBuffer materials;
ByteAddressBuffer staticPrimitives;
ByteAddressBuffer dynamicPrimitives;
SamplerState materialSampler;

#define RASTER_RT_SHADOWS 1
#include "IRasterLights.slang"
#include "IRasterGrid.slang"

#ifndef RASTER_OBSERVATIONS
#define RASTER_OBSERVATIONS 0
#endif
#if RASTER_OBSERVATIONS
#include "IRasterDirectFactor.slang"
RWTexture2D<float4> observedDiffuse;
RWTexture2D<float4> observedSpecular;
#endif

#ifndef RASTER_LIGHT_BVH
#define RASTER_LIGHT_BVH 0
#endif
#if RASTER_LIGHT_BVH
#define gLights lights
#define LIGHT_BVH_ANALYTIC_ONLY
#include "ILightBVH.slang"
#undef gLights
[[SpecializationConstant]] uint directOptions = 1;
static const uint directSamples = directOptions & uint(RasterDirectOptionsBits.SampleMask);
static const bool useSTBN = (directOptions & uint(RasterDirectOptionsBits.STBN)) != 0;
static const bool uniformLights = (directOptions & uint(RasterDirectOptionsBits.Uniform)) != 0;
static const bool useGuide = (directOptions & uint(RasterDirectOptionsBits.NEEAT)) != 0;
static const bool resampleNEE = (directOptions & uint(RasterDirectOptionsBits.ResampleNEE)) != 0;
static const bool hardShadows = (directOptions & uint(RasterDirectOptionsBits.HardShadows)) != 0;
#include "NEE-AT.slang"

// Keep the spatial pattern on the trace grid even at reduced resolutions.
// The atlas is scalar. Use separate translated masks for the ID and each UV axis.
float LightRandom(uint2 tap, uint dimension, float pcg)
{
    if (!useSTBN || globalParams.blueNoiseIndex == ~0u) return pcg;
    return SampleBlueNoise(globalParams.blueNoiseIndex, tap, globalParams.frameNumber, dimension, pcg);
}

float2 EmitterUV(uint2 tap, uint dimension, float2 pcg)
{
    return float2(LightRandom(tap, dimension, pcg.x), LightRandom(tap, dimension + 1, pcg.y));
}

DirectLighting SampleDirect(uint slot, uint2 tap, uint2 pixel, float3 p, float3 n, float3 v,
                            float3 albedo, float metallic, float roughness, bool diffuseOnly, bool fullReceiver,
                            out float prior, out float draws)
{
    DirectLighting result = {};
    float visible = 0, rays = 0;
    quat toLocal = quatRotateToZ(n);
    float3 wo = toLocal.rotate(v);
    LightSampleContext ctx = LightSampleContext(p, dot(n, v) >= 0 ? n : -n);
    BasicPBRBSDF bsdf = BasicPBRBSDF(albedo, metallic, roughness, 0.0f, diffuseOnly);
    PCG rng = PCG(pixel, globalParams.frameNumber, 2u);
    prior = 0;
    draws = 1;
    GSOffsetCount suns = globalParams.lightBVHDistantIndices;
    bool hasLocals = globalParams.lightBVHAnalyticRoot != ~0u;
    if (hasLocals || suns.count > 0u)
    {
        // With one sun and no local emitters the light ID is certain. A disk
        // still benefits from multiple angular samples. A delta sun needs one.
        bool singleSun = !hasLocals && suns.count == 1u;
        uint sunID = ~0u;
        bool deltaSun = false;
        if (singleSun)
        {
            sunID = GSLoad<uint>(lightBVHLightIndices, suns.offset);
            deltaSun = hardShadows || !HasSampleableExtent(GetLight(sunID), p);
        }
        else if (useGuide) ctx.guideTile = ReprojectGuide(p);
        LightGuide guide = LoadGuide(ctx.guideTile);
        uint count = NEECandidateCount(useGuide && !deltaSun);
        uint samples = deltaSun ? 1u : directSamples;
        draws = float(samples);
        PCG nee = PCG(pixel, globalParams.frameNumber, 0x62ae71u);
        float distanceSum = 0, distanceCount = 0;
        // Each stratum gets its own reservoir and at most one shadow ray. A null
        // draw or occlusion contributes zero to the fixed-size mean.
        [loop] for (uint j = 0; j < samples; ++j)
        {
            NEEReservoir reservoir = {};
            uint chosenID = ~0u;
            LightLiSample chosen = LightLiSample();
            float chosenPMF = 0;
            [loop] for (uint i = 0; i < count; ++i)
            {
                bool split = i > 0 || (useGuide && globalParams.neeATIndependentRNG != 0);
                uint dimension = 0x10000000u + 3 * (j * 8 + i);
                uint index = sunID;
                float pmf = 1.0f;
                if (!singleSun)
                {
                    float jitter = LightRandom(tap, dimension, split ? nee.sample() : rng.sample());
                    float u = min((j + jitter) / float(samples), asfloat(0x3f7fffffu));
                    if (!SampleGuided(guide, ctx, u, uniformLights, index, pmf)) continue;
                }
                GSLight light = GetLight(index);
                uint type = GSLightType(light);
                bool pointOrSpot = type == kGSLightTypePoint || type == kGSLightTypeSpot;
                bool finite = !hardShadows && HasSampleableExtent(light, p);
                if (hardShadows)
                    light = PunctualLight(light, p);
                else if ((pointOrSpot || type == kGSLightTypeDirectional) && !finite)
                    light.params.x = 0;
                float2 uv = split ? nee.sample2D() : rng.sample2D();
                if (finite) uv = EmitterUV(tap, dimension + 1, uv);
                LightLiSample sample = SampleAnalyticLight(light, ctx, uv);
                float cutoff = globalParams.rasterMinLightTileIncidentEnergy;
                if (pointOrSpot && (sample.isDelta ? MaxComponent(sample.Li) < cutoff :
                    MaxComponent(light.color * light.power) < cutoff * LengthSquared(light.position - p)))
                    continue;
                if (sample.pdf <= 0) continue;
                if (count == 1 || reservoir.Consider(sample.Li / (sample.pdf * pmf), dot(n, sample.wi), nee.sample()))
                {
                    chosenID = index;
                    chosen = sample;
                    chosenPMF = pmf;
                }
            }
            if (chosenID == ~0u) continue;
            float weight = 1.0f / (chosenPMF * samples);
            if (count > 1) weight *= reservoir.Correction(count);
            float3 diffuse = 0, specular = 0;
            float distance = 0;
            float previousVisible = visible, previousRays = rays;
            AccumulateEmitter(pixel, ctx, GetLight(chosenID), chosen, weight, toLocal, wo, bsdf, fullReceiver,
                              diffuse, specular, distance, visible, rays);
            distanceSum += distance;
            distanceCount += distance > 0 ? 1 : 0;
#if RASTER_OBSERVATIONS
            // Average the pre-resampling priors. RIS changes the winner distribution.
            if (count == 1)
            {
                bool supported = guide.HistoryShare() <= 0 || guide.Probability(chosenID) > 0;
                float vis = rays > previousRays ? saturate(visible - previousVisible) : 1;
                if (supported && any(diffuse + specular > 0)) prior += saturate(chosenPMF) * vis / samples;
            }
#endif
            result.diffuse += diffuse;
            result.specular += specular;
            if (useGuide) RecordFeedback(slot, chosenID, diffuse * albedo + specular, j);
        }
        if (distanceCount > 0) result.distance = distanceSum / distanceCount;
    }
    result.visibility = rays > 0 ? visible / rays : 1;
    return result;
}
#endif

[shader("compute")]
[numthreads(kTileWidth, kTileWidth, 1)]
void main(uint2 tap : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex)
{
    uint2 size;
    diffuseOutput.GetDimensions(size.x, size.y);
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    uint2 pixel = RasterSamplePixel(min(tap, size - 1u), extent, size);
    bool valid = all(tap < size);
    float z = valid ? depth[pixel] : 0;
    float4 packed = z > EPS ? RT1[pixel] : 0;
    bool surface = z > EPS && !RasterUnlit(packed);
    float3 p = surface ? ReconstructScreenPosition(pixel, z, float2(extent), globalParams.inverseViewProj) : 0;
#if !RASTER_LIGHT_BVH
    // Partial tiles must participate in every group barrier.
    if (UseLightTiles())
        CullLights(groupIndex, surface, p);
#endif
    if (!valid) return;
#if RASTER_LIGHT_BVH
    uint slot = ~0u;
    if (useGuide) slot = BeginFeedback(tap);
#endif
    if (!surface)
    {
        diffuseOutput[tap] = 0;
        specularOutput[tap] = 0;
#if RASTER_OBSERVATIONS
        observedDiffuse[tap] = float4(0, 0, 0, -1);
        observedSpecular[tap] = 0;
#endif
        return;
    }
    float4 material = RT0[pixel];
    float3 n = unpackUnitOctahedralSnorm(packed.xy * 2 - 1);
    bool diffuseOnly = (globalParams.dbgMaterialFlags & uint(MaterialFlagsBits.DbgDiffuseOnly)) != 0;
    bool fullReceiver = false;
    uint flags = globalParams.dbgViewFlags;
    if ((flags & uint(ViewFlagsBits.RasterLightmap)) && !(flags & uint(ViewFlagsBits.LightmapIndirectOnly)))
        fullReceiver = LightmapReceiver(flags, GSLoad<GSInstance>(instances, globalParams.instances.offset + instanceID[pixel]));
#if RASTER_LIGHT_BVH
    float prior, draws;
    DirectLighting light = SampleDirect(slot, tap, pixel, p, n, SurfaceToCamera(globalParams, p),
                                        material.rgb, packed.z, material.a, diffuseOnly, fullReceiver, prior, draws);
#else
    DirectLighting light = EvaluateDirect(pixel, p, n, SurfaceToCamera(globalParams, p),
                                          material.rgb, packed.z, material.a, diffuseOnly, fullReceiver);
    float prior = 0, draws = 1;
#endif
#if RASTER_OBSERVATIONS
    float3 F0 = lerp(float3(F0FromIor(1.5f)), material.rgb, packed.z);
    float3 factor = SpecularMaterialFactor(n, SurfaceToCamera(globalParams, p), F0, material.a);
    observedDiffuse[tap] = float4(all(isfinite(light.diffuse)) ? clamp(light.diffuse, 0, 65504) : 0, prior);
    observedSpecular[tap] = float4(all(isfinite(light.specular)) ? clamp(light.specular / factor, 0, 65504) : 0, draws);
#endif
    // Keep diffuse lighting independent of the shadow texel's albedo until the receiver is known.
    diffuseOutput[tap] = float4(clamp(light.diffuse, 0, 65504), light.distance);
    specularOutput[tap] = float4(clamp(light.specular, 0, 65504), light.visibility);
}
