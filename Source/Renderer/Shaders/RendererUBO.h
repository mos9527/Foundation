#pragma once

// Shared renderer uniform layouts. Slang compiles uniform buffers with scalar layout.
#ifdef __cplusplus
#pragma pack(push, 4)
#define RENDERER_UBO_MEMBER
#define RENDERER_UBO_DEFAULT(value) {value}
struct RendererUBO
#else
#define RENDERER_UBO_MEMBER public
#define RENDERER_UBO_DEFAULT(value)
public struct UBO
#endif
{
    // Frame and accumulation
    RENDERER_UBO_MEMBER uint32_t frameNumber;
    RENDERER_UBO_MEMBER uint32_t accumulatedFrames RENDERER_UBO_DEFAULT(0u);
    // Renderers set these to their internal render target dimensions.
    RENDERER_UBO_MEMBER float fbWidth;
    RENDERER_UBO_MEMBER float fbHeight;

    // Camera and lens
    RENDERER_UBO_MEMBER float4x4 view;
    RENDERER_UBO_MEMBER float4x4 proj;
    RENDERER_UBO_MEMBER float4x4 inverseView;
    RENDERER_UBO_MEMBER float4x4 inverseViewProj;
    RENDERER_UBO_MEMBER float4 camPosition;
    RENDERER_UBO_MEMBER float4 camDirection;
    RENDERER_UBO_MEMBER float camEV RENDERER_UBO_DEFAULT(0.0f);
    RENDERER_UBO_MEMBER float zNear;
    RENDERER_UBO_MEMBER float4 projPlanes; // ij:left, kl:top
    RENDERER_UBO_MEMBER uint32_t cameraProjection RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER float2 cameraTanHalfFov RENDERER_UBO_DEFAULT(1.0f); // Half view width and height for orthographic cameras.
    // The requested lens can differ from the perspective view used for shading and temporal history.
    RENDERER_UBO_MEMBER uint32_t displayProjection RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER float2 displayTanHalfFov RENDERER_UBO_DEFAULT(1.0f);
    RENDERER_UBO_MEMBER float aperture RENDERER_UBO_DEFAULT(0.0f); // Aperture radius in world units.
    RENDERER_UBO_MEMBER float focalDistance RENDERER_UBO_DEFAULT(1e1);
    RENDERER_UBO_MEMBER uint32_t apertureBlades RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER float apertureRotation RENDERER_UBO_DEFAULT(0.0f);
    RENDERER_UBO_MEMBER float apertureRatio RENDERER_UBO_DEFAULT(1.0f);

    // Camera history and jitter
    RENDERER_UBO_MEMBER float4x4 previousViewProj;
    RENDERER_UBO_MEMBER uint32_t cameraHistoryFrame RENDERER_UBO_DEFAULT(UINT32_MAX);
    RENDERER_UBO_MEMBER float2 rasterJitterNDC RENDERER_UBO_DEFAULT();
    RENDERER_UBO_MEMBER float2 previousRasterJitterNDC RENDERER_UBO_DEFAULT();

    // Scene tables and motion history
    RENDERER_UBO_MEMBER GSOffsetCount instances;
    RENDERER_UBO_MEMBER GSOffsetCount materials;
    RENDERER_UBO_MEMBER GSOffsetCount volumes;
    RENDERER_UBO_MEMBER GSOffsetCount probeVolumes RENDERER_UBO_DEFAULT();
    RENDERER_UBO_MEMBER GSOffsetCount reflectionProbes RENDERER_UBO_DEFAULT();
    RENDERER_UBO_MEMBER uint32_t reflectionNormalization RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER GSOffsetCount previousPoses RENDERER_UBO_DEFAULT();
    RENDERER_UBO_MEMBER uint32_t motionHistoryHeld RENDERER_UBO_DEFAULT();

    // Scene lights and light BVH
    RENDERER_UBO_MEMBER GSOffsetCount lights RENDERER_UBO_DEFAULT();
    RENDERER_UBO_MEMBER uint32_t rasterMainLight RENDERER_UBO_DEFAULT(0u); // Relative directional light index, zero if absent.
    RENDERER_UBO_MEMBER GSOffsetCount emissiveClusters RENDERER_UBO_DEFAULT();
    RENDERER_UBO_MEMBER GSOffsetCount lightBVHNodes RENDERER_UBO_DEFAULT();
    RENDERER_UBO_MEMBER GSOffsetCount lightBVHLightIndices RENDERER_UBO_DEFAULT();
    RENDERER_UBO_MEMBER GSOffsetCount lightBVHGlobalIndices RENDERER_UBO_DEFAULT();
    RENDERER_UBO_MEMBER GSOffsetCount lightBVHDistantNodes RENDERER_UBO_DEFAULT();
    RENDERER_UBO_MEMBER GSOffsetCount lightBVHDistantIndices RENDERER_UBO_DEFAULT();
    RENDERER_UBO_MEMBER uint32_t firstLightBVHBitmask RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER uint32_t lightBVHValid RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER uint32_t lightBVHAnalyticRoot RENDERER_UBO_DEFAULT(UINT32_MAX);

    // Environment lighting
    RENDERER_UBO_MEMBER uint32_t hasEnvMap RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER uint32_t envMapTextureIndex RENDERER_UBO_DEFAULT(UINT32_MAX);
    RENDERER_UBO_MEMBER uint32_t envMapSkyIndex RENDERER_UBO_DEFAULT(UINT32_MAX);
    RENDERER_UBO_MEMBER float envRadianceScale RENDERER_UBO_DEFAULT(1.f);
    RENDERER_UBO_MEMBER float3 envAverageColor RENDERER_UBO_DEFAULT();
    RENDERER_UBO_MEMBER uint32_t envMapSpecularIndex RENDERER_UBO_DEFAULT(UINT32_MAX);
    RENDERER_UBO_MEMBER uint32_t envMapMarginalCDFIndex RENDERER_UBO_DEFAULT(UINT32_MAX);
    RENDERER_UBO_MEMBER uint32_t envMapConditionalCDFIndex RENDERER_UBO_DEFAULT(UINT32_MAX);
    RENDERER_UBO_MEMBER uint32_t envMapPrefilteredMips RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER float3 envSHCoeffs[9] RENDERER_UBO_DEFAULT();

    // Shading and sampling lookup tables
    RENDERER_UBO_MEMBER uint32_t energyCompensation RENDERER_UBO_DEFAULT(1u);
    RENDERER_UBO_MEMBER uint32_t ggxLutEIndex RENDERER_UBO_DEFAULT(UINT32_MAX);
    RENDERER_UBO_MEMBER uint32_t ggxLutEavgIndex RENDERER_UBO_DEFAULT(UINT32_MAX);
    RENDERER_UBO_MEMBER uint32_t ggxLutEIORIndex RENDERER_UBO_DEFAULT(UINT32_MAX);
    RENDERER_UBO_MEMBER uint32_t ggxLutEIORavgIndex RENDERER_UBO_DEFAULT(UINT32_MAX);
    RENDERER_UBO_MEMBER uint32_t ggxLutEIORInvIndex RENDERER_UBO_DEFAULT(UINT32_MAX);
    RENDERER_UBO_MEMBER uint32_t ggxLutEIORInvavgIndex RENDERER_UBO_DEFAULT(UINT32_MAX);
    RENDERER_UBO_MEMBER uint32_t sheenLtcIndex RENDERER_UBO_DEFAULT(UINT32_MAX);
    RENDERER_UBO_MEMBER uint32_t blueNoiseIndex RENDERER_UBO_DEFAULT(UINT32_MAX);
    RENDERER_UBO_MEMBER uint32_t rasterCoverageFrame RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER uint32_t rasterPackedHDR RENDERER_UBO_DEFAULT(0u);

    // Raster culling, lighting and fog preview
    RENDERER_UBO_MEMBER float lodThreshold RENDERER_UBO_DEFAULT(1e-3f);
    RENDERER_UBO_MEMBER uint32_t hizLevels;
    RENDERER_UBO_MEMBER uint32_t hizWidth;
    RENDERER_UBO_MEMBER uint32_t hizHeight;
    RENDERER_UBO_MEMBER float rasterRTShadowBias RENDERER_UBO_DEFAULT(0.01f);
    RENDERER_UBO_MEMBER float rasterMinLightTileIncidentEnergy RENDERER_UBO_DEFAULT(1e-1f);
    // Midpoint integration from the camera to the first surface and along each preview light segment.
    RENDERER_UBO_MEMBER uint32_t fogViewSteps RENDERER_UBO_DEFAULT(48u);
    RENDERER_UBO_MEMBER uint32_t fogShadowSteps RENDERER_UBO_DEFAULT(6u);

    // Path tracing
    RENDERER_UBO_MEMBER uint32_t ptMaxBounces RENDERER_UBO_DEFAULT(8u);
    RENDERER_UBO_MEMBER float ptFireflyClamp RENDERER_UBO_DEFAULT(1.0f); // 10^x
    RENDERER_UBO_MEMBER uint32_t ptSamplesPerPixel RENDERER_UBO_DEFAULT(1u); // Always >= 1.
    RENDERER_UBO_MEMBER uint32_t ptPrimaryLightVisibility RENDERER_UBO_DEFAULT(0u); // Analytic lights + sun disks on bounce 0.
    RENDERER_UBO_MEMBER uint32_t ptFogShadowSamples RENDERER_UBO_DEFAULT(1u); // Independent ratio-tracking estimates per visible light sample.
    // Increment on scene edits/camera cuts, not ordinary camera movement. Applied on the next trace.
    RENDERER_UBO_MEMBER uint32_t ptDenoiseHistoryEpoch RENDERER_UBO_DEFAULT(0u);

    // SHARC radiance cache
    RENDERER_UBO_MEMBER float4 sharcPreviousCameraPosition RENDERER_UBO_DEFAULT();
    RENDERER_UBO_MEMBER uint32_t sharcEntries RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER float sharcSceneScale RENDERER_UBO_DEFAULT(50.0f);
    RENDERER_UBO_MEMBER float sharcRadianceScale RENDERER_UBO_DEFAULT(1000.0f);
    RENDERER_UBO_MEMBER uint32_t sharcAccumulationFrames RENDERER_UBO_DEFAULT(20u);
    RENDERER_UBO_MEMBER uint32_t sharcStaleFrames RENDERER_UBO_DEFAULT(60u);
    RENDERER_UBO_MEMBER float sharcRoughnessThreshold RENDERER_UBO_DEFAULT(0.4f);
    RENDERER_UBO_MEMBER uint32_t sharcEnabled RENDERER_UBO_DEFAULT(1u);
    RENDERER_UBO_MEMBER uint32_t sharcUpdateDownscale RENDERER_UBO_DEFAULT(5u);

    // Material residency snapshot shared by all views of this scene frame.
    RENDERER_UBO_MEMBER uint32_t textureAddressLo RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER uint32_t textureAddressHi RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER uint32_t textureCount RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER uint32_t textureFrame RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER uint32_t textureFeedback RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER float textureAnisotropy RENDERER_UBO_DEFAULT(1.0f);
    RENDERER_UBO_MEMBER int textureDetailBias RENDERER_UBO_DEFAULT(0);
    RENDERER_UBO_MEMBER uint32_t textureMipDebug RENDERER_UBO_DEFAULT(0u);

    // Per-view lightmap data. Addresses are split for the 4-byte scalar UBO layout.
    RENDERER_UBO_MEMBER uint32_t lightmapBindingsLo RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER uint32_t lightmapBindingsHi RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER uint32_t lightmapTexelsLo RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER uint32_t lightmapTexelsHi RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER uint32_t lightmapSize RENDERER_UBO_DEFAULT(0u);

    // Debug views
    RENDERER_UBO_MEMBER float dbgProbeEV RENDERER_UBO_DEFAULT(0.0f); // Irradiance and Bake Only, before tonemapping.
    RENDERER_UBO_MEMBER uint32_t dbgShowOutline RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER uint32_t dbgViewFlags RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER uint32_t dbgMaterialFlags RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER uint32_t visibilityDebug RENDERER_UBO_DEFAULT(0u); // Triangle ID, instance ID, barycentrics, facing, reactive mask.
    // Nonnegative values select one source mip for all path-traced material reads.
    RENDERER_UBO_MEMBER int ptMaterialMip RENDERER_UBO_DEFAULT(-1);
    RENDERER_UBO_MEMBER uint32_t rasterQueueMask RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER uint32_t rasterDebugQueues RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER uint32_t fogViewMask[4] RENDERER_UBO_DEFAULT(); // Camera rays only. Higher IDs stay visible.
    RENDERER_UBO_MEMBER uint32_t rasterFaceCulling RENDERER_UBO_DEFAULT(1u);

    // Live controls shared by raster and primary-surface path tracing.
    RENDERER_UBO_MEMBER float neeATHistoryShare RENDERER_UBO_DEFAULT(0.5f);
    RENDERER_UBO_MEMBER uint32_t neeATMinSamples RENDERER_UBO_DEFAULT(2u);
    RENDERER_UBO_MEMBER float neeATWeightExponent RENDERER_UBO_DEFAULT(0.5f);
    RENDERER_UBO_MEMBER uint32_t neeATJitter RENDERER_UBO_DEFAULT(1u);
    RENDERER_UBO_MEMBER uint32_t neeATTopUp RENDERER_UBO_DEFAULT(1u);
    RENDERER_UBO_MEMBER uint32_t neeATIndependentRNG RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER uint32_t neeATDenseFeedback RENDERER_UBO_DEFAULT(1u);
    // With NEE-AT enabled, rebuild the graph when crossing between one and multiple candidates.
    RENDERER_UBO_MEMBER uint32_t neeATCandidates RENDERER_UBO_DEFAULT(1u);
    RENDERER_UBO_MEMBER uint32_t probeSharedVisibility RENDERER_UBO_DEFAULT(1u);
    RENDERER_UBO_MEMBER float probeNoiseRadius RENDERER_UBO_DEFAULT(.04f); // Lit surface tangent disk in metres.
};

// Here fbWidth/fbHeight are display dimensions; renderWidth/renderHeight address the internal targets.
#ifdef __cplusplus
struct PostprocessUBO
#else
public struct PostprocessUBO
#endif
{
    RENDERER_UBO_MEMBER float camEV RENDERER_UBO_DEFAULT(0.0f);
    RENDERER_UBO_MEMBER uint32_t viewLutIndex RENDERER_UBO_DEFAULT(UINT32_MAX);
    RENDERER_UBO_MEMBER uint32_t dbgShowOutline RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER uint32_t accumulatedFrames RENDERER_UBO_DEFAULT(0u);
    RENDERER_UBO_MEMBER float fbWidth RENDERER_UBO_DEFAULT(1.0f);
    RENDERER_UBO_MEMBER float fbHeight RENDERER_UBO_DEFAULT(1.0f);
    RENDERER_UBO_MEMBER uint32_t outlineInstanceId RENDERER_UBO_DEFAULT(~0u);
    RENDERER_UBO_MEMBER float renderWidth RENDERER_UBO_DEFAULT(1.0f);
    RENDERER_UBO_MEMBER float renderHeight RENDERER_UBO_DEFAULT(1.0f);
    RENDERER_UBO_MEMBER uint32_t dbgViewFlags RENDERER_UBO_DEFAULT(0u);
};

#undef RENDERER_UBO_MEMBER
#undef RENDERER_UBO_DEFAULT
#ifdef __cplusplus
#pragma pack(pop)
static_assert(sizeof(PostprocessUBO) == 40);
#endif
