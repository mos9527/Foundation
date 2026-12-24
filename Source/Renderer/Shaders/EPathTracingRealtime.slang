/**
 * @file
 * @brief Realtime path tracing and RELAX signal generation.
 * @note References:
 *  - Bitterli et al., ReSTIR for dynamic direct lighting (see the TODO below)
 *    - https://research.nvidia.com/labs/rtr/publication/bitterli2020spatiotemporal/
 *  - NRD Sample, an alternative glass path with separate radiance lookup and compositing
 *    - https://github.com/NVIDIA-RTX/NRD-Sample/blob/457df82699e97622ec0f4e1f5f092c09242f12e7/Shaders/RaytracingShared.hlsli#L804-L830
 *    - https://github.com/NVIDIA-RTX/NRD-Sample/blob/457df82699e97622ec0f4e1f5f092c09242f12e7/Shaders/TraceTransparent.cs.hlsl#L57-L92
 *    - https://github.com/NVIDIA-RTX/NRD-Sample/blob/457df82699e97622ec0f4e1f5f092c09242f12e7/Shaders/TraceTransparent.cs.hlsl#L249-L268
 */

// "Realtime" Path Tracer
// TODO:
//  [] ReSTIR DI
//  [] Object motion vectors for animated scenes
#define PT_LIGHT_FEEDBACK (!SHARC_UPDATE)
#include "IPathTracing.slang"
#ifndef PT_WITH_NRD
#define PT_WITH_NRD 0
#endif
#ifndef SHARC_QUERY
#define SHARC_QUERY 0
#endif
#if SHARC_QUERY || SHARC_UPDATE
#include "ISharcIntegration.slang"
#endif

#if !SHARC_UPDATE
[[vk::image_format("r8")]] RWTexture2D<float> reactiveMask;
#endif

#if !SHARC_UPDATE && PT_WITH_NRD
#include "NRD.hlsli"
import IPTLightingGrid;
[[vk::image_format("rgb10_a2")]] RWTexture2D<float4> denoiserNormalRoughness;
RWTexture2D<float4> denoiserDiffuseFactor;
RWTexture2D<float4> denoiserSpecularFactor;
RWTexture2D<float> denoiserLinearDepth;
#endif

struct DenoiserMaterialGuide
{
    float4 albedoMetallic;
    float roughness;
    float transmission;
    float opacity;
    float3 specularF0;
    bool emissive;
};

// Raygen
#if !SHARC_UPDATE && PT_WITH_NRD
// Keep lanes doing the same lighting work together. Each half of the launch dimension
// visits one parity, including the unpaired last pixel of an odd extent.
uint InterleaveLightingPixels(uint index, uint extent, uint firstParity)
{
    uint firstCount = (extent + 1u - firstParity) >> 1u;
    return index < firstCount ? 2u * index + firstParity : 2u * (index - firstCount) + (firstParity ^ 1u);
}
#endif

void RayGenerationImpl(uint2 launchPixel)
{
    uint2 pix = launchPixel;
#if SHARC_UPDATE
    uint downscale = max(globalParams.sharcUpdateDownscale, 1u);
    uint sample = globalParams.frameNumber % (downscale * downscale);
    pix = launchPixel * downscale + uint2(sample % downscale, sample / downscale);
#endif
    if (pix.x >= uint(globalParams.fbWidth) || pix.y >= uint(globalParams.fbHeight))
        return;

#if !SHARC_UPDATE && PT_WITH_NRD
    PTLightingSampling mode = PTLightingSampling(kCompileOptions >> kPTLightingSamplingShift);
    if (PTLightingStepY(mode) == 2u)
        pix.y = InterleaveLightingPixels(pix.y, uint(globalParams.fbHeight), 0u);
    if (PTUsesCheckerboard(mode) || PTLightingStepX(mode) == 2u)
    {
        uint parity = PTUsesCheckerboard(mode) ? PTDiffuseColumn(pix.y / PTLightingStepY(mode), globalParams.frameNumber) : 0u;
        pix.x = InterleaveLightingPixels(pix.x, uint(globalParams.fbWidth), parity);
    }
#endif
    PCG rng = PCG(pix, globalParams.frameNumber);
    uint slot = ~0u;
#if PT_LIGHT_FEEDBACK
    if (useGuide)
    {
        PTLightingSampling rate = PTLightingSampling(kCompileOptions >> kPTLightingSamplingShift);
        slot = BeginFeedback(pix, uint2(PTLightingStepX(rate), PTLightingStepY(rate)));
    }
#endif
    PathTrace(pix, rng, slot);
}

#ifdef USE_SER
[shader("raygeneration")]
void RayGeneration()
{
    RayGenerationImpl(DispatchRaysIndex().xy);
}
#else
[shader("compute")]
[numthreads(8, 8, 1)]
void ComputeMain(uint3 tid : SV_DispatchThreadID)
{
    RayGenerationImpl(tid.xy);
}
#endif

void SampleMaterials(uint channel, GSMaterial material, HitState hit,
                     out float4 baseColor, out float4 normalTBN,
                     out float4 pbrMetalRough, out float4 emissive, out float transmission)
{
    baseColor = material.baseColorFactor;
    if (material.baseColorTexture != ~0u)
        baseColor *= SampleMaterialTexture(hit, channel, material.baseColorTexture, material.baseColorUV);
    if ((globalParams.dbgMaterialFlags & uint32_t(MaterialFlagsBits.DbgWhiteBaseColor)) != 0u)
        baseColor = float4(1.0f, 1.0f, 1.0f, baseColor.a);

    normalTBN = float4(0.0f, 0.0f, 1.0f, 0.0f);
    if (material.normalTexture != ~0u)
    {
        float2 xy = (SampleMaterialTexture(hit, channel, material.normalTexture, material.normalUV).xy * 2.0f - 1.0f)
                  * material.normalScale;
        normalTBN.xyz = float3(xy, sqrt(saturate(1.0f - dot(xy, xy))));
    }

    pbrMetalRough = float4(1.0f, material.roughnessFactor, material.metallicFactor, 1.0f);
    if (material.metallicRoughnessTexture != ~0u)
        pbrMetalRough *= SampleMaterialTexture(hit, channel, material.metallicRoughnessTexture, material.metallicRoughnessUV);

    emissive = float4(material.emissiveFactor, 0.0f);
    if (material.emissiveTexture != ~0u)
        emissive *= SampleMaterialTexture(hit, channel, material.emissiveTexture, material.emissiveUV);

    transmission = material.transmissionFactor;
    if (material.transmissionTexture != ~0u)
        transmission *= SampleMaterialTexture(hit, channel, material.transmissionTexture, material.transmissionUV).r;

    if ((globalParams.dbgMaterialFlags & uint32_t(MaterialFlagsBits.DbgDiffuseOnly)) != 0u)
    {
        pbrMetalRough.y = 1.0f;
        pbrMetalRough.z = 0.0f;
        transmission = 0.0f;
    }
}

IMaterial MakeMaterial(uint channel, HitPayload payload, inout HitState hit, float3 view, out float3 wo,
                       out DenoiserMaterialGuide guide, out float3 sharcMaterialDemodulation, out float sharcRoughness)
{
    float4 baseColor4, normalTBN, pbrMetalRough, emissive4;
    float transmission;
    GSInstance inst = LoadSceneInstance(payload.instance);
    GSMaterial material = LoadMaterial(inst.materialIndex);
    SampleMaterials(channel, material, hit, baseColor4, normalTBN, pbrMetalRough, emissive4, transmission);
    // Use the actual material roughness even in NoSHARC variants, before any cache-update clamp.
    guide.albedoMetallic = float4(baseColor4.xyz, saturate(pbrMetalRough.z));
    guide.roughness = saturate(pbrMetalRough.y);
    guide.transmission = (1.0f - guide.albedoMetallic.a) * saturate(transmission);
    guide.opacity = saturate(baseColor4.a);
    float ior = max(1.0f, material.ior);
    guide.specularF0 = lerp(float3(F0FromIor(ior)), baseColor4.xyz, guide.albedoMetallic.a);
    guide.emissive = any(emissive4.xyz > 0.0f);
    SetHitShadingNormal(hit, hit.tangent * normalTBN.x + hit.bitangent * normalTBN.y + hit.normal * normalTBN.z);
    wo = WorldToShadingLocal(hit, view);
    bool diffuseOnly = (globalParams.dbgMaterialFlags & uint32_t(MaterialFlagsBits.DbgDiffuseOnly)) != 0u;

#if SHARC_QUERY || SHARC_UPDATE
    sharcRoughness = pbrMetalRough.y;
    sharcMaterialDemodulation = SharcMaterialFactor(baseColor4.xyz, pbrMetalRough.z, guide.specularF0, diffuseOnly);
#else
    sharcRoughness = 0.0f;
    sharcMaterialDemodulation = float3(0.0f);
#endif
#if SHARC_UPDATE
    pbrMetalRough.y = max(globalParams.sharcRoughnessThreshold, pbrMetalRough.y);
#endif
    return BasicPBRMaterial(baseColor4.xyz, pbrMetalRough.z, pbrMetalRough.y, emissive4.xyz,
                            transmission, diffuseOnly, ior, wo, globalParams.ggxLutEIndex);
}

float3 VisualizeTextureLOD(HitPayload payload, float2 uvDX, float2 uvDY)
{
    GSInstance inst = LoadSceneInstance(payload.instance);
    GSMaterial material = LoadMaterial(inst.materialIndex);
    if (material.baseColorTexture == ~0u)
        return float3(0.0f);

    return MaterialMipColor(globalParams, material.baseColorTexture, material.baseColorUV, uvDX, uvDY,
                            (kCompileOptions & uint32_t(PTCompileOptionsBits.ForceTextureLOD0)) != 0);
}

#if SHARC_QUERY || SHARC_UPDATE
SharcHitData MakeSharcHitData(HitState hit, float3 materialDemodulation)
{
    SharcHitData data;
    data.positionWorld = hit.position;
    data.normalWorld = hit.geometryNormal;
    data.materialDemodulation = materialDemodulation;
    data.emissive = float3(0.0f);
    return data;
}
#endif

void PathTrace<S : ISampler>(uint2 pix, inout S rng, uint slot)
{
#if !SHARC_UPDATE
    const bool reconstruct = (kCompileOptions & uint32_t(PTCompileOptionsBits.TemporalReconstruction)) != 0u;
    if (reconstruct)
        reactiveMask[pix] = 0.0f;
#endif
#if !SHARC_UPDATE && PT_WITH_NRD
    const bool writeDenoiserGuides = (kCompileOptions & uint32_t(PTCompileOptionsBits.DenoiserGuides)) != 0u;
    const PTLightingSampling sampling = PTLightingSampling(kCompileOptions >> kPTLightingSamplingShift);
    uint2 lightingStep = PTLightingStep(sampling);
    uint2 lightingPixel = pix / lightingStep;
    bool checkerboard = PTUsesCheckerboard(sampling) && globalParams.fbWidth > 1.0f;
    bool diffuseCell = (lightingPixel.x & 1u) == PTDiffuseColumn(lightingPixel.y, globalParams.frameNumber);
    bool primaryGuideValid = true;
    float3 diffuseFactor = 1.0f, specularFactor = 1.0f;
    bool packRadiance = false;
    float2 hitDistance = 0.0f;
    bool measuredBounce = false;
    if (writeDenoiserGuides)
    {
        // Initialize every pixel, including misses and all debug/early-return paths.
        denoiserNormalRoughness[pix] = float4(0.0f);
        denoiserDiffuseFactor[pix] = float4(0.0f);
        denoiserSpecularFactor[pix] = float4(0.0f);
        denoiserLinearDepth[pix] = 1e20f;
    }
#endif
    float3 beta = float3(1);
#if !SHARC_UPDATE
    float etaScale = 1.0f;
#endif
    PathRadiance radiance = PathRadiance();
    AOVCategory firstBounceCategory = AOVCategory::Undefined;
    float lastSamplePDF = 0.0f;
    LightSampleContext lastLightCtx = LightSampleContext(float3(0.0f), float3(0.0f));
#if SHARC_QUERY || SHARC_UPDATE
    SharcParameters sharcParameters = MakeSharcParameters();
#endif
#if SHARC_UPDATE
    SharcState sharcState;
    SharcInit(sharcState);
#endif
#if SHARC_QUERY
    float sharcPathRoughness = 0.0f;
#endif
    bool hasAnyDebugView = false;
#if !SHARC_UPDATE
    const uint supportedDebugViewFlags =
        uint32_t(ViewFlagsBits.BaseColor) | uint32_t(ViewFlagsBits.Normal) |
        uint32_t(ViewFlagsBits.Position) | uint32_t(ViewFlagsBits.TextureLOD);
    hasAnyDebugView = (globalParams.dbgViewFlags & supportedDebugViewFlags) != 0u;
#if SHARC_QUERY
    if ((globalParams.dbgViewFlags & uint32_t(ViewFlagsBits.SHARCOccupancy)) != 0u)
    {
        uint2 screenSize = uint2(globalParams.fbWidth, globalParams.fbHeight);
        float3 color = HashGridDebugOccupancy(pix, screenSize, sharcParameters.hashGridData);
        WritePrimaryInstanceID(pix, INSTANCE_NO_HIT);
        diffuse[pix] = float4(color, 1.0f);
        specular[pix] = float4(0.0f);
        depth[pix] = 0.0f;
        return;
    }
#endif
#endif
    // Raygen
    CameraRay cameraRay = GenerateCameraRay(pix, rng, false, hasAnyDebugView);
    RayDesc ray = cameraRay.ray;
    RayCone currentRayCone = cameraRay.rayCone;
    uint primaryInstance = INSTANCE_NO_HIT;
    float primaryDepth = 0.0f;
    uint bounce = 0u;
    uint analyticPasses = 0u;
    while (bounce <= globalParams.ptMaxBounces)
    {
        HitPayload payload;

        RayQuery<RAY_FLAG_NONE> q;
        q.TraceRayInline(TLAS, RAY_FLAG_NONE, uint(GSRayMask::SurfacesAndLights), ray);
        float2 bestProceduralBary = float2(0.0f);
        while (q.Proceed())
        {
            if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
            {
                uint instance = q.CandidateInstanceID();
                if (IsCurveInstance(instance))
                {
                    q.CommitNonOpaqueTriangleHit();
                    continue;
                }
                uint primitive = q.CandidatePrimitiveIndex();
                float2 bary = q.CandidateTriangleBarycentrics();
                if (!EvaluateOpacityAlphaTest(instance, primitive, bary, rng, bounce == 0u, pix, globalParams.frameNumber))
                {
                    q.CommitNonOpaqueTriangleHit();
                }
            }
            else if (IsLightInstance(q.CandidateInstanceID()))
            {
                if (bounce == 0u && globalParams.ptPrimaryLightVisibility == 0u)
                    continue;
                uint instance = q.CandidateInstanceID();
                GSLight gl = LoadSceneLight(GetLightIndex(instance));
                float3 ro = q.CandidateObjectRayOrigin();
                float3 rd = q.CandidateObjectRayDirection();
                float t;
                float2 localPos;
                if (EvaluateLightIntersection(GSLightType(gl), ro, rd, q.RayTMin(), q.CommittedRayT(), t, localPos))
                {
                    bestProceduralBary = localPos;
                    q.CommitProceduralPrimitiveHit(t);
                }
            }
        }
        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        {
            payload.instance = q.CommittedInstanceID();
            payload.primitive = q.CommittedPrimitiveIndex();
            payload.bary = q.CommittedTriangleBarycentrics();
            payload.hitT = q.CommittedRayT();
        }
        else if (q.CommittedStatus() == COMMITTED_PROCEDURAL_PRIMITIVE_HIT)
        {
            payload.instance = q.CommittedInstanceID();
            payload.primitive = q.CommittedPrimitiveIndex();
            payload.bary = bestProceduralBary;
            payload.hitT = q.CommittedRayT();
        }
        else
        {
            payload.instance = INSTANCE_NO_HIT;
        }

        #ifdef USE_SER
            uint coherenceHint = BuildSERCoherenceHint(payload, bounce);
            ReorderThread(coherenceHint, kSERCoherenceHintBits);
        #endif

        // Outgoing direction
        float3 view = -ray.Direction;
        HitRecord hit = MakeHitRecord(payload, ray);
        ray.TMin = EPS_TMin;

#if !SHARC_UPDATE && PT_WITH_NRD
        // Measure the sampled lobe's first secondary segment, including cache hits and misses.
        if (writeDenoiserGuides && bounce == 1u && !measuredBounce)
        {
            float distance = hit.kind == HitKind::None ? NRD_FP16_MAX : hit.raw.hitT;
            if (firstBounceCategory == AOVCategory::Diffuse)
                hitDistance.x = distance;
            else
                hitDistance.y = distance;
            measuredBounce = true;
        }
#endif
        float3 hitPoint;
        if (!hasAnyDebugView &&
            AddAnalyticLightHitEmission(hit, ray.Direction, view, beta, bounce, firstBounceCategory,
                                        lastSamplePDF, lastLightCtx, radiance, hitPoint))
        {
#if !SHARC_UPDATE && PT_WITH_NRD
            // Analytic emitters can be followed by another primary hit; its guides do not
            // describe the visible emitter, so leave this pixel out of spatial filtering.
            if (bounce == 0u)
                primaryGuideValid = false;
#endif
            currentRayCone.width += currentRayCone.spreadSlope * hit.raw.hitT;
            if (++analyticPasses > 64u)
                break;
            ray.Origin = hitPoint + ray.Direction * EPS_TMin;
            ray.TMax = max(EPS_TMin, ray.TMax - hit.raw.hitT - EPS_TMin);
            continue;
        }
        ray.TMax = INF;
        analyticPasses = 0u;

        if (hit.kind == HitKind::None)
        {
#if SHARC_UPDATE
            // The previous cache vertex used NEE. Weight the competing BSDF
            // sample just as in the query path, especially for a small sun.
            PathRadiance miss = PathRadiance();
            AddInfiniteMiss(view, float3(1), bounce, firstBounceCategory, lastSamplePDF, lastLightCtx, miss);
            SharcUpdateMiss(sharcParameters, sharcState, miss.diffuse + miss.specular);
#else
            if (!hasAnyDebugView)
                AddInfiniteMiss(view, beta, bounce, firstBounceCategory, lastSamplePDF, lastLightCtx, radiance);
#endif
            break;
        }

        if (!IsMaterialSurfaceHit(hit.kind))
            break;

        currentRayCone.width += currentRayCone.spreadSlope * hit.raw.hitT;

        HitState hitState;
        if (hit.kind == HitKind::Curve)
        {
            GSInstance inst = LoadSceneInstance(hit.raw.instance);
            hitState = GetCurveHitState(inst.resourceOffset, hit.raw.primitive, hit.raw.bary, inst,
                               ray.Origin, ray.Direction, hit.raw.hitT);
        }
        else
        {
            GSInstance inst = LoadSceneInstance(hit.raw.instance);
            hitState = GetHitState(inst.resourceOffset, hit.raw.primitive, hit.raw.bary, inst, ray.Origin, ray.Direction, hit.raw.hitT, currentRayCone.width);
        }

        float3 wo;
        DenoiserMaterialGuide materialGuide;
        float3 sharcMaterialDemodulation;
        float sharcRoughness;
        IMaterial material = MakeMaterial(
            MaterialFeedbackChannel(globalParams, pix, bounce == 0), hit.raw, hitState, view, wo, materialGuide, sharcMaterialDemodulation, sharcRoughness);

#if !SHARC_UPDATE
        if (hasAnyDebugView && bounce == 0)
        {
            specular[pix] = diffuse[pix] = float4(0.0f);
            uint flags = globalParams.dbgViewFlags;
            if ((flags & uint32_t(ViewFlagsBits.BaseColor)) != 0u)
                diffuse[pix] = float4(materialGuide.albedoMetallic.xyz, 1.0f);
            if ((flags & uint32_t(ViewFlagsBits.Normal)) != 0u)
                diffuse[pix] = float4(hitState.normal * 0.5f + 0.5f, 1.0f);
            if ((flags & uint32_t(ViewFlagsBits.Position)) != 0u)
                diffuse[pix] = float4(hitState.position, 1.0f);
            if ((flags & uint32_t(ViewFlagsBits.TextureLOD)) != 0u)
                diffuse[pix] = float4(VisualizeTextureLOD(hit.raw, hitState.uvDX, hitState.uvDY), 1.0f);
            WritePrimaryInstanceID(pix, hit.raw.instance);
            depth[pix] = WorldToNDCDepth(hitState.position);
            return;
        }
#endif

        if (bounce == 0u)
        {
            primaryInstance = hit.raw.instance;
            primaryDepth = WorldToNDCDepth(hitState.position);
#if !SHARC_UPDATE
            if (reconstruct)
            {
                // A cutout can reveal the background on the next frame. A refractor's primary
                // motion describes its surface, although its radiance also comes from behind it.
                float coverage = materialGuide.opacity;
                float reactive = max(2.0f * coverage * (1.0f - coverage), 0.5f * materialGuide.transmission);
                if (reactive > 0.0f)
                    reactiveMask[pix] = reactive;
            }
#endif
#if !SHARC_UPDATE && PT_WITH_NRD
            float viewZ = -mul(globalParams.view, float4(hitState.position, 1.0f)).z;
            packRadiance = writeDenoiserGuides && primaryGuideValid && !materialGuide.emissive &&
                viewZ > 0.0f && viewZ < kPTDenoisingRange;
#if SHARC_QUERY
            uint sharcDebug = uint32_t(ViewFlagsBits.SHARCGrid) | uint32_t(ViewFlagsBits.SHARCRadiance);
            packRadiance = packRadiance && (globalParams.dbgViewFlags & sharcDebug) == 0u;
#endif
            if (packRadiance)
            {
                float4 base = materialGuide.albedoMetallic;
                float3 albedo = base.rgb * (1.0f - base.a - materialGuide.transmission);
                NRD_MaterialFactors(hitState.normal, view, albedo, materialGuide.specularF0,
                                    materialGuide.roughness, diffuseFactor, specularFactor);
                // RELAX filters reflection and refraction together in the specular AOV.
                // Include the transmitted tint when removing the material response.
                specularFactor += (1.0f - specularFactor) * base.rgb * materialGuide.transmission;
                float materialID = materialGuide.transmission > 0.0f ? kPTGlassMaterialID : 0.0f;
                denoiserNormalRoughness[pix] =
                    NRD_FrontEnd_PackNormalAndRoughness(hitState.normal, materialGuide.roughness, materialID);
                denoiserDiffuseFactor[pix] = float4(diffuseFactor, 1.0f);
                denoiserSpecularFactor[pix] = float4(specularFactor, 1.0f);
                denoiserLinearDepth[pix] = viewZ;
                // Visibility, motion and material guides still cover every pixel.
                if (any(pix != lightingPixel * lightingStep))
                    break;
            }
#endif
        }

        // Emission belongs to this surface hit. Evaluate it with the incoming segment's MIS weight.
        PathRadiance hitEmission = PathRadiance();
        if (!AddEmissiveClusterHitEmission(hit.raw, hitState, ray.Direction, beta, bounce,
                                           firstBounceCategory, lastSamplePDF, lastLightCtx, hitEmission))
            AddSurfaceEmissive(material, wo, beta, bounce, firstBounceCategory, hitEmission);

#if !SHARC_UPDATE
        radiance.diffuse += hitEmission.diffuse;
        radiance.specular += hitEmission.specular;
#if SHARC_QUERY
        if (bounce == 0 &&
            (globalParams.dbgViewFlags & uint32_t(ViewFlagsBits.SHARCRadiance)) != 0u)
        {
            SharcHitData sharcHit = MakeSharcHitData(hitState, sharcMaterialDemodulation);
            float3 cachedRadiance;
            if (!SharcGetCachedRadiance(sharcParameters, sharcHit, cachedRadiance, false))
                cachedRadiance = float3(0.0f);
            WritePrimaryInstanceID(pix, hit.raw.instance);
            diffuse[pix] = float4(cachedRadiance + hitEmission.diffuse + hitEmission.specular, 1.0f);
            specular[pix] = float4(0.0f);
            depth[pix] = WorldToNDCDepth(hitState.position);
            return;
        }
        if (bounce == 0 &&
            (globalParams.dbgViewFlags & uint32_t(ViewFlagsBits.SHARCGrid)) != 0u)
        {
            float3 color = HashGridDebugColoredHash(
                hitState.position, hitState.geometryNormal, sharcParameters.hashGridParameters);
            WritePrimaryInstanceID(pix, hit.raw.instance);
            diffuse[pix] = float4(color, 1.0f);
            specular[pix] = float4(0.0f);
            depth[pix] = WorldToNDCDepth(hitState.position);
            return;
        }
#endif
#endif

        float3 localBeta = beta;
        IBSDF bsdf = material.GetSurface();

#if SHARC_QUERY
        if (globalParams.sharcEnabled != 0u && bounce > 0)
        {
            SharcHitData sharcHit = MakeSharcHitData(hitState, sharcMaterialDemodulation);
            uint gridLevel = HashGridGetLevel(hitState.position, sharcParameters.hashGridParameters);
            float voxelSize = HashGridGetVoxelSize(gridLevel, sharcParameters.hashGridParameters);
            float roughness = min(sharcPathRoughness, 0.99f);
            float alpha = roughness * roughness;
            float footprint = hit.raw.hitT * sqrt(0.5f * alpha * alpha / max(1.0f - alpha * alpha, EPS));
            bool validHit = hit.raw.hitT > voxelSize * sqrt(3.0f) && footprint > voxelSize;
            float3 cachedRadiance;
            if (validHit && SharcGetCachedRadiance(sharcParameters, sharcHit, cachedRadiance, false))
            {
                AddRadianceByCategory(radiance, beta * cachedRadiance, bounce,
                                      firstBounceCategory, AOVCategory::Diffuse, false);
                break;
            }
        }
#endif

        LightSampleContext currentLightCtx =
            LightSampleContext(hitState.position, hitState.normal, !bsdf.HasTransmission());
#if PT_LIGHT_FEEDBACK
        if (useGuide && bounce == 0) currentLightCtx.guideTile = ReprojectGuide(hitState.position);
#endif
        lastLightCtx = currentLightCtx;
#if SHARC_UPDATE
        PathRadiance localRadiance = PathRadiance();
        if (!bsdf.IsDirac())
            AddLocalDirectLighting(hitState, bsdf, wo, float3(1.0f),
                                   0u, AOVCategory::Undefined, rng, currentLightCtx, localRadiance);
        SharcHitData sharcHit = MakeSharcHitData(hitState, sharcMaterialDemodulation);
        // SHaRC propagates emission to earlier vertices while storing only scattered light at this vertex.
        sharcHit.emissive = hitEmission.diffuse + hitEmission.specular;
        if (!SharcUpdateHit(
                sharcParameters, sharcState, sharcHit,
                localRadiance.diffuse + localRadiance.specular, rng.sample()))
            break;
#else
        if (!bsdf.IsDirac())
        {
            float lightDistance = AddLocalDirectLighting(hitState, bsdf, wo, localBeta, bounce,
                                                        firstBounceCategory, rng, currentLightCtx, radiance, slot, pix, globalParams.frameNumber);
#if PT_WITH_NRD
            if (bounce == 0u)
                hitDistance = float2(lightDistance);
#endif
        }
#endif

        if (bounce == globalParams.ptMaxBounces)
            break;

        AOVCategory sampleCategory;
        BSDFSample sample = BSDF_SampleF(bsdf, wo, rng.sample(), rng.sample2D(),
                                         TransportMode::Radiance, BxDFReflTransFlags::All,
                                         sampleCategory);
        if (!sample.IsValid())
            break;
#if !SHARC_UPDATE && PT_WITH_NRD
        // The combined RELAX denoiser consumes just one lobe at this cell. Keep the
        // original mixture PDF and skip paths whose contribution would be discarded.
        if (bounce == 0u && packRadiance && checkerboard && (sampleCategory == AOVCategory::Diffuse) != diffuseCell)
            break;
#endif

        float3 nextBeta = localBeta * sample.f * AbsCosTheta(sample.wi) / sample.pdf;
        if (bounce == 0u)
            firstBounceCategory = sampleCategory;

        // A delta event has no competing light-sampling density.
        lastSamplePDF = IsSpecular(sample.flags) ? 0.0f : sample.pdf;
#if SHARC_UPDATE
        SharcSetThroughput(sharcState, nextBeta);
        beta = float3(1.0f);
#else
        beta = nextBeta;
        if (IsTransmission(sample.flags))
            etaScale *= sample.eta * sample.eta;
        if (!ContinueAfterRussianRoulette(beta, etaScale, bounce, rng))
            break;
#endif

#if SHARC_QUERY
        sharcPathRoughness += IsDiffuse(sample.flags) ? 1.0f : sharcRoughness;
#endif
        ray.Direction = normalize(ShadingLocalToWorld(hitState, sample.wi));
        float3 rayNormalFF = dot(ray.Direction, hitState.geometryNormal) < 0.0f
            ? -hitState.geometryNormal
            : hitState.geometryNormal;
        ray.Origin = OffsetRay(hitState.position, rayNormalFF);
        ++bounce;
    }
#if !SHARC_UPDATE
    WritePrimaryInstanceID(pix, primaryInstance);
    float4 diff = float4(radiance.diffuse, 1.0f), spec = float4(radiance.specular, 1.0f);
#if PT_WITH_NRD
    if (packRadiance)
    {
        // NRD uses a separate hit distance per lobe even when direct and indirect radiance share a signal.
        // https://github.com/NVIDIA-RTX/NRD#hit-distance
        // https://github.com/NVIDIA-RTX/NRD/blob/8f12a22fc90e6a3c7f5da4c9c3103633c842963a/README.md#combined-denoising-of-direct-and-indirect-lighting
        diff = RELAX_FrontEnd_PackRadianceAndHitDist(radiance.diffuse / diffuseFactor, hitDistance.x, true);
        spec = RELAX_FrontEnd_PackRadianceAndHitDist(radiance.specular / specularFactor, hitDistance.y, true);
    }
#endif
    diffuse[pix] = diff;
    specular[pix] = spec;
    depth[pix] = primaryDepth;
#endif
}
