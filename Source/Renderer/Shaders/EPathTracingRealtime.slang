// "Realtime" Path Tracer
// TODO:
//  [] ReSTIR DI
//  [] Object motion vectors for animated scenes
#include "IPathTracing.slang"
#ifndef GLASS_RESOLVE
#define GLASS_RESOLVE 0
#endif
#ifndef PT_WITH_NRD
#define PT_WITH_NRD 0
#endif
#ifndef SHARC_QUERY
#define SHARC_QUERY 0
#endif
#if SHARC_QUERY || SHARC_UPDATE
#include "ISharcIntegration.slang"
#endif

#if !SHARC_UPDATE && PT_WITH_NRD
#include "NRD.hlsli"
[[vk::image_format("rgb10_a2")]] RWTexture2D<float4> denoiserNormalRoughness;
RWTexture2D<float4> denoiserDiffuseFactor;
RWTexture2D<float4> denoiserSpecularFactor;
RWTexture2D<float> denoiserLinearDepth;
#endif

#if GLASS_RESOLVE
import IScreenSpace;
Texture2D<uint> glassMask, opaqueID;
Texture2D<float4> opaqueDiffuse, opaqueSpecular;
Texture2D<float> opaqueDepth;
RWTexture2D<float2> glassMotionOffset;

// Relative to glass-surface motion, a flat mirror's image reprojects at the virtual
// distance along the primary ray. Straight transmission has the same construction.
float2 VirtualMotionOffset(RayDesc camera, float front, float endpoint)
{
    if (front <= 0 || endpoint <= front) return 0;
    float4 glass = mul(globalParams.previousViewProj, float4(camera.Origin + camera.Direction * front, 1));
    float4 virtualHit = endpoint >= INF ? mul(globalParams.previousViewProj, float4(camera.Direction, 0))
        : mul(globalParams.previousViewProj, float4(camera.Origin + camera.Direction * endpoint, 1));
    if (glass.w <= 1e-5f || virtualHit.w <= 1e-5f) return 0;
    return (virtualHit.xy / virtualHit.w - glass.xy / glass.w) * float2(0.5f, -0.5f);
}

bool TryOpaqueRadiance(float3 position, float3 normal, float3 view, uint id, out float3 radiance)
{
    radiance = 0;
    float2 uv;
    float w;
    if (dot(normal, view) * dot(normal, SurfaceToCamera(globalParams, position)) <= 0 ||
        !ProjectScreenPosition(position, globalParams.view, globalParams.proj, uv, w))
        return false;
    float2 extent = float2(globalParams.fbWidth, globalParams.fbHeight);
    uint2 pixel = uint2(uv * extent);
    if (opaqueID[pixel] != id || opaqueDepth[pixel] <= 0)
        return false;
    float3 visible = ReconstructScreenPosition(pixel, opaqueDepth[pixel], extent, globalParams.inverseViewProj);
    float pixelWidth = 2.0f * w / (extent.y * abs(globalParams.proj[1][1]));
    if (length(visible - position) > max(1e-4f, 2 * pixelWidth / max(0.1f, abs(dot(normal, view)))))
        return false;
    radiance = opaqueDiffuse[pixel].rgb + opaqueSpecular[pixel].rgb;
    return true;
}
#elif !SHARC_UPDATE && PT_WITH_NRD
RWTexture2D<uint> glassMask;
#endif

struct DenoiserMaterialGuide
{
    float4 albedoMetallic;
    float roughness;
    float transmission;
    float3 specularF0;
    bool emissive;
};

// Raygen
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

    PCG rng = PCG(pix, globalParams.frameNumber);
#if GLASS_RESOLVE
    if (!glassMask[pix])
    {
        glassMotionOffset[pix] = 0;
        diffuse[pix] = opaqueDiffuse[pix];
        specular[pix] = opaqueSpecular[pix];
        depth[pix] = opaqueDepth[pix];
        instanceIDBuffer[pix] = opaqueID[pix];
        return;
    }
    // Replay the same jittered primary ray and alpha coverage in both branches.
    float3 motionSum = 0;
    [loop]
    for (uint branch = 1; branch <= 2; ++branch)
    {
        PCG pathRng = rng;
        PathTrace(pix, pathRng, branch, motionSum);
    }
    glassMotionOffset[pix] = motionSum.xy / max(motionSum.z, 1e-6f);
#else
    float3 unusedMotion = 0;
    PathTrace(pix, rng, 0u, unusedMotion);
#endif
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

void SampleMaterials(GSMaterial material, float2 uv, float2 uvDX, float2 uvDY,
                          out float4 baseColor, out float4 normalTBN,
                          out float4 pbrMetalRough, out float4 emissive, out float transmission)
{
    baseColor = material.baseColorFactor;
    if (material.baseColorTexture != ~0u)
        baseColor *= SampleMaterialTexture(material.baseColorTexture, uv, uvDX, uvDY);
    if ((globalParams.dbgMaterialFlags & uint32_t(MaterialFlagsBits.DbgWhiteBaseColor)) != 0u)
        baseColor = float4(1.0f, 1.0f, 1.0f, baseColor.a);

    normalTBN = float4(0.0f, 0.0f, 1.0f, 0.0f);
    if (material.normalTexture != ~0u)
    {
        float2 xy = (SampleMaterialTexture(material.normalTexture, uv, uvDX, uvDY).xy * 2.0f - 1.0f)
                  * material.normalScale;
        normalTBN.xyz = float3(xy, sqrt(saturate(1.0f - dot(xy, xy))));
    }

    pbrMetalRough = float4(1.0f, material.roughnessFactor, material.metallicFactor, 1.0f);
    if (material.metallicRoughnessTexture != ~0u)
        pbrMetalRough *= SampleMaterialTexture(material.metallicRoughnessTexture, uv, uvDX, uvDY);

    emissive = float4(material.emissiveFactor, 0.0f);
    if (material.emissiveTexture != ~0u)
        emissive *= SampleMaterialTexture(material.emissiveTexture, uv, uvDX, uvDY);

    transmission = material.transmissionFactor;
    if (material.transmissionTexture != ~0u)
        transmission *= SampleMaterialTexture(material.transmissionTexture, uv, uvDX, uvDY).r;

    if ((globalParams.dbgMaterialFlags & uint32_t(MaterialFlagsBits.DbgDiffuseOnly)) != 0u)
    {
        pbrMetalRough.y = 1.0f;
        pbrMetalRough.z = 0.0f;
        transmission = 0.0f;
    }
}

IMaterial MakeMaterial(HitPayload payload, inout HitState hit, float3 view, out float3 wo,
                       out DenoiserMaterialGuide guide, out float3 sharcMaterialDemodulation, out float sharcRoughness)
{
    float4 baseColor4, normalTBN, pbrMetalRough, emissive4;
    float transmission;
    GSInstance inst = LoadSceneInstance(payload.instance);
    GSMaterial material = LoadMaterial(inst.materialIndex);
    SampleMaterials(material, hit.uv, hit.uvDX, hit.uvDY,
                             baseColor4, normalTBN, pbrMetalRough, emissive4, transmission);
    // Use the actual material roughness even in NoSHARC variants, before any cache-update clamp.
    guide.albedoMetallic = float4(baseColor4.xyz, saturate(pbrMetalRough.z));
    guide.roughness = saturate(pbrMetalRough.y);
    guide.transmission = (1.0f - guide.albedoMetallic.a) * saturate(transmission);
    float ior = max(1.0f, material.ior);
    guide.specularF0 = lerp(float3(F0FromIor(ior)), baseColor4.xyz, guide.albedoMetallic.a);
    guide.emissive = any(emissive4.xyz > 0.0f);
    SetHitShadingNormal(hit, hit.tangent * normalTBN.x + hit.bitangent * normalTBN.y + hit.normal * normalTBN.z);
    wo = WorldToShadingLocal(hit, view);
    bool diffuseOnly = (globalParams.dbgMaterialFlags & uint32_t(MaterialFlagsBits.DbgDiffuseOnly)) != 0u;

#if SHARC_QUERY || SHARC_UPDATE
    sharcRoughness = pbrMetalRough.y;
    float3 diffuseAlbedo = baseColor4.xyz * (1.0f - pbrMetalRough.z);
    float3 specularF0 = guide.specularF0;
    float3 specularFAvg = specularF0 + (1.0f - specularF0) * (1.0f / 21.0f);
    sharcMaterialDemodulation = diffuseOnly
        ? max(diffuseAlbedo, float3(0.05f))
        : max(diffuseAlbedo, float3(0.05f)) +
          max(specularF0, float3(0.02f)) * dot(specularFAvg, float3(0.2126f, 0.7152f, 0.0722f));
#else
    sharcRoughness = 0.0f;
    sharcMaterialDemodulation = float3(0.0f);
#endif
#if SHARC_UPDATE
    pbrMetalRough.y = max(globalParams.sharcRoughnessThreshold, pbrMetalRough.y);
#endif
    return BasicPBRMaterial(baseColor4.xyz, pbrMetalRough.z, pbrMetalRough.y, emissive4.xyz, transmission, diffuseOnly, ior);
}

float3 VisualizeTextureLOD(HitPayload payload, float2 uvDX, float2 uvDY)
{
    GSInstance inst = LoadSceneInstance(payload.instance);
    GSMaterial material = LoadMaterial(inst.materialIndex);
    if (material.baseColorTexture == ~0u)
        return float3(0.0f);

    if ((kCompileOptions & uint32_t(PTCompileOptionsBits.ForceTextureLOD0)) != 0u)
        return VisualizeApproximateMipLevel(0.0f);

    uint width, height;
    gTextures2D[NonUniformResourceIndex(material.baseColorTexture)].GetDimensions(width, height);
    float mipLevel = ApproximateMipLevelFromUVGradient(uvDX, uvDY, width, height);
    return VisualizeApproximateMipLevel(mipLevel);
}

#if SHARC_QUERY || SHARC_UPDATE
SharcHitData MakeSharcHitData(HitState hit, float3 materialDemodulation)
{
    SharcHitData data;
    data.positionWorld = hit.position;
    data.normalWorld = hit.geometryNormal;
    data.materialDemodulation = materialDemodulation;
    return data;
}
#endif

void PathTrace<S : ISampler>(uint2 pix, inout S rng, uint glassBranch, inout float3 motionSum)
{
#if !SHARC_UPDATE && PT_WITH_NRD
    const bool writeDenoiserGuides = (kCompileOptions & uint32_t(PTCompileOptionsBits.DenoiserGuides)) != 0u;
    bool primaryGuideValid = true;
    float3 diffuseFactor = 1.0f, specularFactor = 1.0f;
    bool packRadiance = false;
    float2 hitDistance = 0.0f;
    bool measuredBounce = false;
    if (writeDenoiserGuides)
    {
        glassMask[pix] = 0;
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
#if GLASS_RESOLVE
    float frontDistance = 0, opticalDistance = 0;
    bool followingGlass = true;
#endif
    RayDesc ray = cameraRay.ray;
    RayCone currentRayCone = cameraRay.rayCone;
    uint primaryInstance = INSTANCE_NO_HIT;
    float primaryDepth = 0.0f;
    bool sampledDiffuse = false;
    uint bounce = 0u;
    uint analyticPasses = 0u;
    while (bounce <= globalParams.ptMaxBounces)
    {
        HitPayload payload;

        RayQuery<RAY_FLAG_NONE> q;
        q.TraceRayInline(TLAS, RAY_FLAG_NONE, 0xFF, ray);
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
                if (!EvaluateOpacityAlphaTest(instance, primitive, bary, rng))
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
        analyticPasses = 0u;

        if (hit.kind == HitKind::None)
        {
#if GLASS_RESOLVE
            if (followingGlass) opticalDistance = INF;
#endif
#if SHARC_UPDATE
            InfiniteLight env = MakeEnvironmentLight(LoadSceneLight(0u));
            SharcUpdateMiss(sharcParameters, sharcState, EvaluateInfiniteMissRadiance(-view, env));
#else
            if (!hasAnyDebugView)
                AddInfiniteMiss(view, beta, bounce, firstBounceCategory, lastSamplePDF, lastLightCtx, radiance);
#endif
            break;
        }

        if (!IsMaterialSurfaceHit(hit.kind))
            break;

        float surfaceConeWidth = currentRayCone.width + currentRayCone.spreadSlope * hit.raw.hitT;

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
            hitState = GetHitState(inst.resourceOffset, hit.raw.primitive, hit.raw.bary, inst, ray.Origin, ray.Direction, hit.raw.hitT, surfaceConeWidth);
        }

        float3 wo;
        DenoiserMaterialGuide materialGuide;
        float3 sharcMaterialDemodulation;
        float sharcRoughness;
        IMaterial material = MakeMaterial(
            hit.raw, hitState, view, wo, materialGuide, sharcMaterialDemodulation, sharcRoughness);

#if !SHARC_UPDATE && PT_WITH_NRD
        uint cacheDebug = uint(ViewFlagsBits.SHARCGrid) | uint(ViewFlagsBits.SHARCRadiance);
        if (writeDenoiserGuides && bounce == 0 && materialGuide.transmission > 0 && !hasAnyDebugView &&
            (globalParams.dbgViewFlags & cacheDebug) == 0)
        {
            glassMask[pix] = 1;
            // Keep the same origin and advance by one representable distance past this interface.
            ray.TMin = asfloat(asuint(hit.raw.hitT) + 1u);
            ray.TMax = max(ray.TMin, ray.TMax);
            continue;
        }
#endif
#if GLASS_RESOLVE
        bool firstOpaqueEndpoint = followingGlass && bounce > 0 && materialGuide.transmission <= 0;
        if (followingGlass)
        {
            if (bounce == 0)
                frontDistance = length(hitState.position - cameraRay.ray.Origin);
            opticalDistance += bounce == 0 ? frontDistance : hit.raw.hitT;
            followingGlass = materialGuide.transmission > 0.0f;
        }
#endif
        currentRayCone.width = surfaceConeWidth;
        if (glassBranch == 2 && bounce == 0)
            radiance = PathRadiance(); // The reflection branch already includes foreground analytic emitters.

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
                denoiserNormalRoughness[pix] =
                    NRD_FrontEnd_PackNormalAndRoughness(hitState.normal, materialGuide.roughness, 0.0f);
                denoiserDiffuseFactor[pix] = float4(diffuseFactor, 1.0f);
                denoiserSpecularFactor[pix] = float4(specularFactor, 1.0f);
                denoiserLinearDepth[pix] = viewZ;
            }
#endif
        }

#if !SHARC_UPDATE
#if SHARC_QUERY
        if (bounce == 0 &&
            (globalParams.dbgViewFlags & uint32_t(ViewFlagsBits.SHARCRadiance)) != 0u)
        {
            SharcHitData sharcHit = MakeSharcHitData(hitState, sharcMaterialDemodulation);
            float3 cachedRadiance = float3(0.0f);
            SharcGetCachedRadiance(sharcParameters, sharcHit, cachedRadiance, false);
            WritePrimaryInstanceID(pix, hit.raw.instance);
            diffuse[pix] = float4(cachedRadiance, 1.0f);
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

        bool suppress = globalParams.traceCaustics == 0 && sampledDiffuse &&
            IsCausticSurface(materialGuide.roughness, materialGuide.albedoMetallic.a, materialGuide.transmission);
        float3 localBeta = beta;
        IBSDF bsdf = material.GetSurface();

#if GLASS_RESOLVE
        bool opaqueEndpoint = firstOpaqueEndpoint && !sampledDiffuse &&
            (!materialGuide.emissive || lastSamplePDF == 0);
        float3 screenLight;
        if (opaqueEndpoint && TryOpaqueRadiance(hitState.position, hitState.geometryNormal, view, hit.raw.instance, screenLight))
        {
            AddRadianceByCategory(radiance, beta * screenLight, bounce, firstBounceCategory, AOVCategory::Specular, false);
            break;
        }
#endif

#if SHARC_QUERY
        if (globalParams.sharcEnabled != 0u && bounce > 0 && !suppress)
        {
            SharcHitData sharcHit = MakeSharcHitData(hitState, sharcMaterialDemodulation);
            uint gridLevel = HashGridGetLevel(hitState.position, sharcParameters.hashGridParameters);
            float voxelSize = HashGridGetVoxelSize(gridLevel, sharcParameters.hashGridParameters);
            float roughness = min(sharcPathRoughness, 0.99f);
            float alpha = roughness * roughness;
            float footprint = hit.raw.hitT * sqrt(0.5f * alpha * alpha / max(1.0f - alpha * alpha, EPS));
            bool validHit = hit.raw.hitT > voxelSize * sqrt(3.0f) && footprint > voxelSize;
#if GLASS_RESOLVE
            validHit = materialGuide.transmission <= 0 && (validHit || opaqueEndpoint);
#endif
            float3 cachedRadiance;
            if (validHit && SharcGetCachedRadiance(sharcParameters, sharcHit, cachedRadiance, false))
            {
                AddRadianceByCategory(radiance, beta * cachedRadiance, bounce,
                                      firstBounceCategory, AOVCategory::Diffuse, false);
                break;
            }
        }
#endif

        LightSampleContext previousLightCtx = lastLightCtx;
        LightSampleContext currentLightCtx =
            LightSampleContext(hitState.position, hitState.normal, !bsdf.HasTransmission());
#if SHARC_UPDATE
        PathRadiance localRadiance = PathRadiance();
        if (!AddEmissiveClusterHitEmission(hit.raw, hitState, ray.Direction, float3(1.0f),
                                           0u, AOVCategory::Undefined, lastSamplePDF,
                                           previousLightCtx, localRadiance))
            AddSurfaceEmissive(
                material, wo, float3(1.0f), 0u, AOVCategory::Undefined, localRadiance);
        lastLightCtx = currentLightCtx;
        if (!bsdf.IsDirac())
            AddLocalDirectLighting(hitState, bsdf, wo, float3(1.0f),
                                   0u, AOVCategory::Undefined, rng, currentLightCtx, localRadiance, suppress);
        SharcHitData sharcHit = MakeSharcHitData(hitState, sharcMaterialDemodulation);
        if (!SharcUpdateHit(
                sharcParameters, sharcState, sharcHit,
                localRadiance.diffuse + localRadiance.specular, rng.sample()))
            break;
#else
        bool shadeHere = bounce != 0 || glassBranch != 2;
        if (shadeHere && !AddEmissiveClusterHitEmission(hit.raw, hitState, ray.Direction, localBeta,
                                           bounce, firstBounceCategory, lastSamplePDF,
                                           previousLightCtx, radiance))
            AddSurfaceEmissive(material, wo, localBeta, bounce, firstBounceCategory, radiance);
        lastLightCtx = currentLightCtx;
        if (shadeHere && !bsdf.IsDirac())
        {
            float lightDistance = AddLocalDirectLighting(hitState, bsdf, wo, localBeta, bounce,
                                                        firstBounceCategory, rng, currentLightCtx, radiance, suppress,
                                                        bounce == 0 && glassBranch != 0);
#if PT_WITH_NRD
            if (bounce == 0u)
                hitDistance = float2(lightDistance);
#endif
        }
#endif

        if (bounce == globalParams.ptMaxBounces)
            break;

        AOVCategory sampleCategory;
        BxDFReflTransFlags allowed = BxDFReflTransFlags::All;
        if (bounce == 0 && glassBranch != 0)
            allowed = glassBranch == 1 ? BxDFReflTransFlags::Reflection : BxDFReflTransFlags::Transmission;
        BSDFSample sample = SamplePathContinuation(bsdf, wo, rng.sample(), rng.sample2D(),
                                         allowed, suppress, sampleCategory);
        if (!sample.IsValid())
            break;
        sampledDiffuse = sampledDiffuse || IsDiffuse(sample.flags);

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
        ray.TMax = INF;
        ++bounce;
    }
#if !SHARC_UPDATE
    WritePrimaryInstanceID(pix, primaryInstance);
    float4 diff = float4(radiance.diffuse, 1.0f), spec = float4(radiance.specular, 1.0f);
#if PT_WITH_NRD
    if (packRadiance)
    {
        diff = RELAX_FrontEnd_PackRadianceAndHitDist(radiance.diffuse / diffuseFactor, hitDistance.x, true);
        spec = RELAX_FrontEnd_PackRadianceAndHitDist(radiance.specular / specularFactor, hitDistance.y, true);
    }
#endif
#if GLASS_RESOLVE
    float energy = dot(radiance.specular, float3(0.2126f, 0.7152f, 0.0722f));
    motionSum += float3(VirtualMotionOffset(cameraRay.ray, frontDistance, opticalDistance) * energy, energy);
    if (glassBranch == 2)
    {
        diff.rgb += diffuse[pix].rgb;
        spec.rgb += specular[pix].rgb;
    }
#endif
    diffuse[pix] = diff;
    specular[pix] = spec;
    depth[pix] = primaryDepth;
#endif
}
