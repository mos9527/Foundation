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

#if RASTER_OBSERVATIONS
#include "IRasterDirectFactor.slang"
RWTexture2DArray<float4> observedDiffuse;
RWTexture2DArray<float4> observedSpecular;

void Observe(uint2 tap, uint stream, float3 d, float3 s, float3 factor, float prior)
{
    // A negative prior means no observation. A traced, blocked emitter still counts.
    uint3 at = uint3(tap, stream);
    observedDiffuse[at] = float4(all(isfinite(d)) ? clamp(d, 0, 65504) : 0, prior);
    observedSpecular[at] = float4(all(isfinite(s)) ? clamp(s / factor, 0, 65504) : 0, 0);
}
#endif

#ifndef RASTER_LIGHT_BVH
#define RASTER_LIGHT_BVH 0
#endif
#if RASTER_LIGHT_BVH
#define gLights lights
#define LIGHT_BVH_ANALYTIC_ONLY
#include "ILightBVH.slang"
#undef gLights
[[SpecializationConstant]] uint localOptions = 2;
static const uint localPeriod = localOptions & 7u;
static const bool uniformLights = (localOptions & 8u) != 0;
static const bool useGuide = (localOptions & 16u) != 0;
#include "NEE-AT.slang"

DirectLighting SampleDirect(uint slot, bool sampleLocal, uint2 pixel, float3 p, float3 n, float3 v,
                            float3 albedo, float metallic, float roughness, bool diffuseOnly, bool fullReceiver,
                            out DirectLighting distant, out DirectLighting local, out float prior)
{
    DirectLighting result = {};
    float visible = 0, rays = 0;
    quat toLocal = quatRotateToZ(n);
    float3 wo = toLocal.rotate(v);
    LightSampleContext ctx = LightSampleContext(p, dot(n, v) >= 0 ? n : -n);
    BasicPBRBSDF bsdf = BasicPBRBSDF(albedo, metallic, roughness, 0.0f, diffuseOnly);
    PCG rng = PCG(pixel, globalParams.frameNumber, 2u);
    GSOffsetCount distantIndices = globalParams.lightBVHDistantIndices;
    for (uint i = 0; i < distantIndices.count; ++i)
    {
        uint index = GSLoad<uint>(lightBVHLightIndices, distantIndices.offset + i);
        GSLight light = GetLight(index);
        if (GSLightType(light) != kGSLightTypeDirectional) continue;
        if (ForceHardShadows() || !HasSampleableExtent(light, p)) light.params.x = 0;
        AccumulateEmitter(pixel, ctx, light, SampleAnalyticLight(light, ctx, rng.sample2D()), 1.0f,
                          toLocal, wo, bsdf, fullReceiver, result.diffuse, result.specular, result.distance, visible, rays);
    }

    distant = result;
    local = {};
    prior = 0;
    if (sampleLocal)
    {
        if (useGuide) ctx.guideTile = ReprojectGuide(p);
        uint count = useGuide ? clamp(globalParams.neeATCandidates, 1u, 8u) : 1u;
        PCG nee = PCG(pixel, globalParams.frameNumber, 0x62ae71u);
        NEEReservoir reservoir = {};
        uint chosenID = ~0u;
        LightLiSample chosen = LightLiSample();
        float chosenPMF = 0;
        [loop] for (uint i = 0; i < count; ++i)
        {
            bool split = i > 0 || (useGuide && globalParams.neeATIndependentRNG != 0);
            float u = split ? nee.sample() : rng.sample();
            uint index;
            float pmf;
            if (!SampleGuided(ctx, u, uniformLights, index, pmf)) continue;
            GSLight light = GetLight(index);
            uint type = GSLightType(light);
            bool pointOrSpot = type == kGSLightTypePoint || type == kGSLightTypeSpot;
            if (ForceHardShadows())
                light = PunctualLight(light, p);
            else if (pointOrSpot && !HasSampleableExtent(light, p))
                light.params.x = 0;
            LightLiSample sample = SampleAnalyticLight(light, ctx, split ? nee.sample2D() : rng.sample2D());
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
        if (chosenID != ~0u)
        {
            float weight = float(localPeriod) / chosenPMF;
            if (count > 1) weight *= reservoir.Correction(count);
            float3 diffuse = 0, specular = 0;
            float previousVisible = visible, previousRays = rays;
            AccumulateEmitter(pixel, ctx, GetLight(chosenID), chosen, weight, toLocal, wo, bsdf, fullReceiver,
                              diffuse, specular, result.distance, visible, rays);
            // Feedback and the raw AOV retain phase compensation. Reconstruction advances
            // local history only on active phases, so its estimator must omit that factor.
            local.diffuse = diffuse / float(localPeriod);
            local.specular = specular / float(localPeriod);
#if RASTER_OBSERVATIONS
            // The mixture PMF is the draw probability only before reservoir resampling.
            // Do not turn a bright RIS winner into a high-confidence measurement.
            if (count == 1)
            {
                LightGuide guide = LoadGuide(ctx.guideTile);
                bool supported = guide.HistoryShare() <= 0 || guide.Probability(chosenID) > 0;
                float vis = rays > previousRays ? saturate(visible - previousVisible) : 1;
                prior = supported && any(diffuse + specular > 0) ? saturate(chosenPMF) * vis : 0;
            }
#endif
            result.diffuse += diffuse;
            result.specular += specular;
            if (useGuide) RecordFeedback(slot, chosenID, diffuse * albedo + specular);
        }
    }
    result.visibility = rays > 0 ? visible / rays : 1;
    return result;
}
#endif

[shader("compute")]
[numthreads(kTileWidth, kTileWidth, 1)]
void main(uint2 tap : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex)
{
#if RASTER_LIGHT_BVH
    if (localPeriod > 1)
    {
        // Each quarter of the group shades one phase of the 2x2 pattern. Only active waves traverse the BVH.
        uint halfWidth = kTileWidth / 2;
        uint quad = groupIndex % (halfWidth * halfWidth);
        uint phase = groupIndex / (halfWidth * halfWidth);
        uint row = phase >> 1;
        uint2 tileOrigin = tap & ~(kTileWidth - 1u);
        tap = tileOrigin + 2 * uint2(quad % halfWidth, quad / halfWidth) + uint2((phase & 1u) ^ row, row);
    }
#endif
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
        Observe(tap, 0, 0, 0, 1, -1);
#if RASTER_LIGHT_BVH
        if (localPeriod > 1) Observe(tap, 1, 0, 0, 1, -1);
#endif
#endif
        return;
    }
#if RASTER_LIGHT_BVH
    // Rotate on the shadow grid. An even framebuffer stride would otherwise lock the phase at reduced resolution.
    uint phase = ((tap.x ^ tap.y) & 1u) | ((tap.y & 1u) << 1);
    bool sampleLocal = globalParams.lightBVHAnalyticRoot != ~0u &&
                       ((phase + globalParams.frameNumber) & (localPeriod - 1u)) == 0;
#if !RASTER_OBSERVATIONS
    if (!sampleLocal && globalParams.lightBVHDistantIndices.count == 0)
    {
        diffuseOutput[tap] = 0;
        specularOutput[tap] = float4(0, 0, 0, 1);
        return;
    }
#endif
#endif
    float4 material = RT0[pixel];
    float3 n = unpackUnitOctahedralSnorm(packed.xy * 2 - 1);
    bool diffuseOnly = (globalParams.dbgMaterialFlags & uint(MaterialFlagsBits.DbgDiffuseOnly)) != 0;
    bool fullReceiver = false;
    uint flags = globalParams.dbgViewFlags;
    if ((flags & uint(ViewFlagsBits.RasterLightmap)) && !(flags & uint(ViewFlagsBits.LightmapIndirectOnly)))
        fullReceiver = LightmapReceiver(flags, GSLoad<GSInstance>(instances, globalParams.instances.offset + instanceID[pixel]));
#if RASTER_LIGHT_BVH
    DirectLighting distant, local;
    float prior;
    DirectLighting light = SampleDirect(slot, sampleLocal, pixel, p, n, SurfaceToCamera(globalParams, p),
                                        material.rgb, packed.z, material.a, diffuseOnly, fullReceiver, distant, local, prior);
#else
    DirectLighting light = EvaluateDirect(pixel, p, n, SurfaceToCamera(globalParams, p),
                                          material.rgb, packed.z, material.a, diffuseOnly, fullReceiver);
    float prior = 0;
#endif
#if RASTER_OBSERVATIONS
    float3 F0 = lerp(float3(F0FromIor(1.5f)), material.rgb, packed.z);
    float3 factor = SpecularMaterialFactor(n, SurfaceToCamera(globalParams, p), F0, material.a);
#if RASTER_LIGHT_BVH
    if (localPeriod > 1)
    {
        bool hasLocal = globalParams.lightBVHAnalyticRoot != ~0u;
        Observe(tap, 0, local.diffuse, local.specular, factor, !hasLocal ? 1 : sampleLocal ? prior : -1);
        Observe(tap, 1, distant.diffuse, distant.specular, factor, ForceHardShadows() ? 1 : 0);
    }
    else
#endif
        Observe(tap, 0, light.diffuse, light.specular, factor, prior);
#endif
    // Keep diffuse lighting independent of the shadow texel's albedo until the receiver is known.
    diffuseOutput[tap] = float4(clamp(light.diffuse, 0, 65504), light.distance);
    specularOutput[tap] = float4(clamp(light.specular, 0, 65504), light.visibility);
}
