#pragma once
#include <Math/ModelViewProjection.hpp>
#include <RenderCore/Renderer.hpp>
#include "GPUScene.hpp"
#include "RenderFeature.hpp"
#include "Shaders/Flags.h"
#include "Shaders/CameraLens.h"
#include "Shaders/Froxel.h"
using namespace Foundation;
using namespace Foundation::Math;
using namespace Foundation::RenderCore;

#include "Shaders/RendererUBO.h"


inline void UpdateRendererCameraUBO(RendererUBO& ubo, uint32_t frameNumber, float4x4 const& view,
                                    float4x4 const& proj, float2 jitterNDC = {})
{
    float4x4 clipTranslation{1.0f};
    clipTranslation[3][0] = jitterNDC.x;
    clipTranslation[3][1] = jitterNDC.y;
    float4x4 const jitteredProj = clipTranslation * proj;
    if (ubo.cameraHistoryFrame != frameNumber)
    {
        ubo.sharcPreviousCameraPosition = ubo.camPosition;
        ubo.previousViewProj =
            ubo.cameraHistoryFrame == UINT32_MAX ? jitteredProj * view : ubo.proj * ubo.view;
        ubo.previousRasterJitterNDC = ubo.cameraHistoryFrame == UINT32_MAX ? jitterNDC : ubo.rasterJitterNDC;
        ubo.cameraHistoryFrame = frameNumber;
    }
    ubo.frameNumber = frameNumber;
    ubo.view = view;
    ubo.proj = jitteredProj;
    ubo.rasterJitterNDC = jitterNDC;
    ubo.inverseView = inverse(view);
    ubo.inverseViewProj = inverse(jitteredProj * view);
    ubo.cameraTanHalfFov = float2{1.0f / proj[0][0], 1.0f / proj[1][1]};
    ubo.displayProjection = ubo.cameraProjection;
    ubo.displayTanHalfFov = ubo.cameraTanHalfFov;
}

inline constexpr uint32_t SupportedCameraProjection(RendererKind kind, uint32_t projection)
{
    return kind == RendererKind::Progressive || IsMatrixProjection(projection) ||
           projection == to_integer(CameraProjection::Panini) || projection == to_integer(CameraProjection::Fisheye) ||
           projection == to_integer(CameraProjection::FisheyeEquisolid)
        ? projection : to_integer(CameraProjection::Perspective);
}

// Keep a finite source frustum as corner rays approach the horizon. Uncovered directions
// are masked in the display pass, preserving the requested lens scale everywhere else.
inline constexpr float kMaxFisheyeSourceAngle = radians(85.f);

// Pass the original unjittered camera matrix by value. All rendering (including culling,
// ray generation and reconstruction) uses the fitted projection. Only presentation uses the lens.
inline void UpdateRendererCameraUBO(RendererUBO& ubo, uint32_t frameNumber, float4x4 const& view,
                                    float4x4 proj, float2 jitterNDC, RendererKind kind, uint32_t projection)
{
    projection = SupportedCameraProjection(kind, projection);
    const float2 lens{1.f / proj[0][0], 1.f / proj[1][1]};
    ubo.cameraProjection = projection;
    if (kind != RendererKind::Progressive && !IsMatrixProjection(projection))
    {
        ubo.cameraProjection = to_integer(CameraProjection::Perspective);
        // Panini d=1 already fits. For a fisheye, the corners maximize tan(theta) / radius.
        if (projection != to_integer(CameraProjection::Panini))
        {
            const float aspect = lens.x / lens.y;
            const float radius = length(float2(aspect, 1.f));
            const float angle = FisheyeAngle(radius, std::atan(lens.y), projection);
            proj[1][1] = radius / std::tan(std::min(angle, kMaxFisheyeSourceAngle));
            proj[0][0] = proj[1][1] / aspect;
        }
    }
    UpdateRendererCameraUBO(ubo, frameNumber, view, proj, jitterNDC);
    ubo.projPlanes = planeSymmetric(proj);
    ubo.displayProjection = projection;
    ubo.displayTanHalfFov = lens;
}

inline constexpr auto kRasterRTFeatures = ViewFlagsBits::EnableRasterRTShadows |
    ViewFlagsBits::EnableRasterRTScreenReflections | ViewFlagsBits::EnableRasterRTScreenIndirect;
inline constexpr auto kRasterShadowModifiers = ViewFlagsBits::ForceRasterHardShadows | ViewFlagsBits::RasterSunOnlyShadows;

inline constexpr const char* kPTLightingSamplingNames[]{"Full resolution", "Checkerboard", "Checkerboard, half height",
                                                        "Quarter resolution"};

// Caster policy for the G-buffer direct pass. ForceOpaque and SkipTraversal are diagnostics.
enum class RasterShadowCasters : uint32_t { Full, CutoutOnly, OpaqueOnly, ForceOpaque, SkipTraversal };
enum class RasterDenoiser : uint32_t { Auto, Raw, RELAX, DIRECT };
enum class RasterBackLayer : uint32_t { FullForward, IndirectOnly, Unlit };
enum class RasterFrontLayer : uint32_t { Off, Capture, Match, Full };
enum class RasterTransparency : uint32_t { ForwardReference = 1, AVBOIT = 2 };
inline constexpr char const* kRasterTransparencyNames[]{"Forward reference", "AVBOIT"};

struct RendererConfig
{
    ViewFlags viewFlags{kRasterRTFeatures};
    MaterialFlags materialFlags{0u};
    CullFlags cullFlags{CullFlagsBits::Frustum | CullFlagsBits::Occlusion | CullFlagsBits::Backface};
    uint32_t probeDebug{}; // 1 bricks, 2 validity, 3 weights, 4 irradiance, 5 bake only, 6 specular sky visibility, 7+ Editor bake metrics.
    bool probeSpecularOcclusion{true}; // Attenuate environment reflections with relightable probes' sky visibility.
    bool probeExactVisibility{}; // Diagnostic ray queries.
    bool probeSharedVisibility{true}; // Apply baked shared-face corrections when available.
    bool temporalReconstruction{}; // Use projection jitter and animated coverage for temporal reconstruction.
    uint32_t fogRenderScalePercent{25}; // Per axis, relative to renderExtent (1-100, raster and realtime PT).
    FroxelSettings froxel{};
    RasterTransparency transparency{RasterTransparency::ForwardReference};
    uint32_t oitTileSize{8}, oitSlices{128};
    float oitRange{128};
    bool oitAdaptive{true};
    bool oitGridShading{}; // Shade AVBOIT at visibility resolution and upsample the layers.
    uint32_t oitView{};
    RasterFrontLayer frontLayer{};
    RasterBackLayer backLayer{};
    bool transmissionShadows{}; // Receive RT shadows on transmissive surfaces. Casting is independent.
    bool frontStatistics{}; // Optional validation counters. Avoid atomics in timing runs.
    struct RasterTransparencyCapture* oitCapture{}; // Optional test readback, populated at graph setup.
    struct RasterMaterialCapture* materialCapture{}; // Optional bin lists and per-pixel resolve counters.
    uint32_t rasterDebugQueues{}; // Nonzero: inspect these source queues together in the G-buffer.
    bool const* rasterPickActive{}; // Optional per-frame request for full-resolution layer picking.
    RHIExtent2D renderExtent{0u, 0u};
    PTSampler ptSampler{PTSampler::Sobol};
    LightSampler lightSamplerMode{LightSampler::BVH};
    bool ptNEEAT{true}; // Guide primary surface NEE with previous-frame contributions.
    bool const* ptRenderPaused{nullptr};
    bool ptShaderExecutionReordering{true};
    bool forceTextureLOD0{false};
    bool energyCompensation{true};
    bool ptPrimaryLightVisibility{false};
    bool ptLightBVHIncludeEmissiveClusters = true;
    bool ptSharc{true};
    uint32_t ptSharcEntries{1u << 22u};
    float ptSharcSceneScale{50.0f};
    uint32_t ptSharcAccumulationFrames{20u};
    uint32_t ptSharcStaleFrames{60u};
    float ptSharcRoughnessThreshold{0.4f};
    uint32_t ptSharcUpdateDownscale{5u};
    // Primary-hit-guided denoiser for the realtime path tracer.
    bool ptDenoise{true};
    PTLightingSampling ptLightingSampling{PTLightingSampling::CheckerboardHalfHeight};
    bool ptDenoiseTemporal{true};
    uint32_t ptDenoiseDiffuseHistory{30u};
    uint32_t ptDenoiseSpecularHistory{30u};
    // Raster-only biased cutoff on scene-linear max RGB incident light, before the BRDF.
    // Independent of exposure; not a bound on outgoing radiance. Zero disables the cutoff.
    float rasterMinLightTileIncidentEnergy{1e-2f};
    // One GGX visible-normal reflection sample per traced pixel.
    float rasterReflectionMaxDistance{1000.0f};
    float rasterReflectionOriginBias{0.001f};
    float rasterReflectionDepthTolerance{0.01f}; // Relative view-depth visibility tolerance
    float rasterReflectionMaxRoughness{0.8f};
    float rasterReflectionScreenFade{0.05f}; // UV border confidence fade
    float rasterReflectionStrength{1.0f}; // Blend with existing environment specular
    // Auto selects DIRECT for direct lighting alone and combined RELAX for screen-space lighting.
    RasterDenoiser rasterDenoiser{RasterDenoiser::Auto};
    bool rasterDenoiseTemporal{true};
    bool rasterDirectSpatial{true};
    uint32_t rasterDirectConfidence{0}; // 0 hybrid, 1 sampling prior, 2 observed moments.
    uint32_t rasterRelaxIterations{2}; // RELAX A-trous passes (2-8), independent of path tracing.
    uint32_t const* rasterDirectDebug{}; // Optional live diagnostic channel. Lifetime matches the graph.
    bool rasterBilinearUpsampling{false}; // Final lighting composition only. Default to edge-aware bilateral filtering.
    RasterShadowCasters rasterShadowCasters{};
    uint32_t rasterShadowScalePercent{50}; // Per-axis resolution of RT direct lighting.
    uint32_t rasterLocalLightSamples{1}; // Shared directional and local shadow budget (1, 2, 4). Zero selects tiled lighting.
    bool rasterLightSTBN{true};
    LightSampler rasterLightSampler{LightSampler::BVH};
    bool rasterNEEAT{false};
    uint32_t rasterGIScalePercent{50}; // Shared by screen-space reflections and diffuse GI.
    uint32_t rasterIndirectSamples{2u}; // Independent single-bounce samples per traced pixel
    float rasterIndirectStrength{1.0f};
    float rasterIndirectMaxDistance{1000.0f};
    float rasterIndirectOriginBias{0.001f};
    float rasterIndirectDepthTolerance{0.01f};
    float rasterIndirectScreenFade{0.05f};
    bool textureAnisoEnable{true};
    float textureAnisoLevel{16.0f};
    bool textureTrilinear{true};
    bool isRendering{false};

    [[nodiscard]] bool UsesFrontLayer() const
    {
        return (frontLayer != RasterFrontLayer::Off || backLayer != RasterBackLayer::FullForward) &&
               !(transparency == RasterTransparency::AVBOIT && oitGridShading) && !oitCapture;
    }

    [[nodiscard]] bool UsesRasterReflections() const
    {
        return (viewFlags & ViewFlagsBits::EnableRasterRTScreenReflections) && rasterReflectionStrength > 0;
    }

    [[nodiscard]] bool UsesRasterIndirect(bool lightmapped = false) const
    {
        return !lightmapped && !(viewFlags & ViewFlagsBits::RasterLightmap) &&
               (viewFlags & ViewFlagsBits::EnableRasterRTScreenIndirect) && rasterIndirectStrength > 0;
    }

    [[nodiscard]] RasterDenoiser EffectiveRasterDenoiser(bool screenGI, bool withNRD) const
    {
        auto mode = rasterDenoiser;
        if (mode == RasterDenoiser::Auto)
            mode = screenGI ? RasterDenoiser::RELAX : RasterDenoiser::DIRECT;
        return mode == RasterDenoiser::RELAX && !withNRD ? RasterDenoiser::Raw : mode;
    }

    [[nodiscard]] uint32_t EffectiveRasterLocalLightSamples() const
    {
        if (viewFlags & ViewFlagsBits::RasterSunOnlyShadows) return 0;
        return rasterLocalLightSamples >= 4 ? 4 : std::min(rasterLocalLightSamples, 2u);
    }
};

inline RHIDeviceSampler::SamplerDesc MakeTextureSamplerDesc(RendererConfig const& cfg)
{
    using SamplerDesc = RHIDeviceSampler::SamplerDesc;
    using MipmapMode = SamplerDesc::Mipmap::MipmapMode;
    return {
        .anisotropy = {.enable = cfg.textureAnisoEnable, .maxLevel = cfg.textureAnisoLevel},
        .mipmap = {.mipmapMode = cfg.textureTrilinear ? MipmapMode::Linear : MipmapMode::Nearest},
        .lod = {.max = 16.0f},
    };
}

struct RendererResources
{
    GPUScene* scene{nullptr};
    ResourceHandle primitiveBuffer{kInvalidHandle};
    ResourceHandle dynamicPrimitiveBuffer{kInvalidHandle};
    ResourceHandle dynamicStagingBuffer{kInvalidHandle};
    ResourceHandle instanceBuffer{kInvalidHandle};
    ResourceHandle previousPoseBuffer{kInvalidHandle};
    ResourceHandle materialBuffer{kInvalidHandle};
    ResourceHandle lightBuffer{kInvalidHandle};
    ResourceHandle emissiveClusterBuffer{kInvalidHandle};
    ResourceHandle lightBVHNodeBuffer{kInvalidHandle};
    ResourceHandle lightBVHLightIndexBuffer{kInvalidHandle};
    ResourceHandle lightBVHBitmaskBuffer{kInvalidHandle};
    ResourceHandle lightBVHNodeIndexBuffer{kInvalidHandle};
    ResourceHandle sobolMatricesBuffer{kInvalidHandle};
    ResourceHandle tlas{kInvalidHandle};
    BindlessPool* textures2D{nullptr};
    BindlessPool* textures3D{nullptr};
    BindlessPool* texturesCube{nullptr};
    bool hasDynamicGeometry{false};
    bool hasDynamicTextures{false};
    bool updatePassScheduled{false};
    // A separate, synchronized scene graph may prepare the TLAS for several cameras.
    bool accelerationStructuresPrepared{false};
    // Rebuild the graph when crossing between empty and populated volume tables to select the PT variant.
    ResourceHandle volumeBuffer{kInvalidHandle};
    ResourceHandle reflectionProbeBuffer{kInvalidHandle};
    ResourceHandle probeVolumeBuffer{kInvalidHandle};
    ResourceHandle probeSpatial{kInvalidHandle};
};

[[nodiscard]] RendererResources CreateGPUSceneRendererResources(Renderer* renderer, GPUScene* scene);

// Register before any GPU geometry producers. Share resources across views of the same scene frame.
void BuildGPUSceneUpdatePass(Renderer* renderer, RendererResources& resources);
inline void BuildGPUSceneHostUpdatePass(Renderer* renderer, RendererResources& resources)
{
    BuildGPUSceneUpdatePass(renderer, resources);
}
void BuildGPUSceneAccelerationStructureUpdatePass(Renderer* renderer, RendererResources& resources);
;
void BuildGPUSceneLightBVHRefitPasses(Renderer* renderer, RendererResources& resources, ResourceHandle ubo);

template <typename FSetup, typename FRecord>
PassHandle BuildGPUSceneTextures2DUpdatePass(Renderer* renderer, StringView name, RendererResources const& resources,
                                             FSetup&& setup, FRecord&& record)
{
    CHECK(renderer);
    CHECK(resources.scene);
    PassHandle preTransition = renderer->CreatePass(
        Format("{} Pre-Transition", name), RHIDeviceQueueType::Graphics, 100u, FSetupDefault{},
        [resources](PassHandle, Renderer*, RHICommandList* cmd)
        { resources.scene->BeginDynamicTextureGPU(cmd, false, GPUScene::DynamicTextureGPUAccess::UAV); });
    PassHandle update = renderer->CreatePass(
        name, RHIDeviceQueueType::Compute, 100u,
        [resources, preTransition, setup = std::forward<FSetup>(setup)](PassHandle self, Renderer* r) mutable
        {
            r->BindPass(self, preTransition);
            r->BindDescriptorSetWrite(self, "gStorageTextures2D",
                                      resources.textures2D->GetStorageDescriptorSetLayout(),
                                      resources.textures2D->GetDescriptorSetLayout());
            setup(self, r);
        },
        [resources, record = std::forward<FRecord>(record)](PassHandle self, Renderer* r, RHICommandList* cmd) mutable
        {
            r->CmdBindDescriptorSet(self, cmd, "gStorageTextures2D", resources.textures2D->GetStorageDescriptorSet());
            record(self, r, cmd);
        });
    return renderer->CreatePass(
        Format("{} Post-Transition", name), RHIDeviceQueueType::Graphics, 100u,
        [resources, update](PassHandle self, Renderer* r)
        {
            r->BindPass(self, update);
            r->BindDescriptorSetWrite(self, resources.textures2D->GetStorageDescriptorSetLayout(),
                                      resources.textures2D->GetDescriptorSetLayout());
        },
        [resources](PassHandle, Renderer*, RHICommandList* cmd)
        { resources.scene->EndDynamicTextureGPU(cmd, false, GPUScene::DynamicTextureGPUAccess::UAV); });
}

template <typename FSetup, typename FRecord>
PassHandle BuildGPUSceneTextures3DUpdatePass(Renderer* renderer, StringView name, RendererResources const& resources,
                                             FSetup&& setup, FRecord&& record)
{
    CHECK(renderer);
    CHECK(resources.scene);
    PassHandle preTransition = renderer->CreatePass(
        Format("{} Pre-Transition", name), RHIDeviceQueueType::Graphics, 100u, FSetupDefault{},
        [resources](PassHandle, Renderer*, RHICommandList* cmd)
        { resources.scene->BeginDynamicTextureGPU(cmd, true, GPUScene::DynamicTextureGPUAccess::UAV); });
    PassHandle update = renderer->CreatePass(
        name, RHIDeviceQueueType::Compute, 100u,
        [resources, preTransition, setup = std::forward<FSetup>(setup)](PassHandle self, Renderer* r) mutable
        {
            r->BindPass(self, preTransition);
            r->BindDescriptorSetWrite(self, "gStorageTextures3D",
                                      resources.textures3D->GetStorageDescriptorSetLayout(),
                                      resources.textures3D->GetDescriptorSetLayout());
            setup(self, r);
        },
        [resources, record = std::forward<FRecord>(record)](PassHandle self, Renderer* r, RHICommandList* cmd) mutable
        {
            r->CmdBindDescriptorSet(self, cmd, "gStorageTextures3D", resources.textures3D->GetStorageDescriptorSet());
            record(self, r, cmd);
        });
    return renderer->CreatePass(
        Format("{} Post-Transition", name), RHIDeviceQueueType::Graphics, 100u,
        [resources, update](PassHandle self, Renderer* r)
        {
            r->BindPass(self, update);
            r->BindDescriptorSetWrite(self, resources.textures3D->GetStorageDescriptorSetLayout(),
                                      resources.textures3D->GetDescriptorSetLayout());
        },
        [resources](PassHandle, Renderer*, RHICommandList* cmd)
        { resources.scene->EndDynamicTextureGPU(cmd, true, GPUScene::DynamicTextureGPUAccess::UAV); });
}

template <typename FSetup, typename FRecord>
PassHandle BuildGPUSceneTexturesCubeUpdatePass(Renderer* renderer, StringView name, RendererResources const& resources,
                                               FSetup&& setup, FRecord&& record)
{
    CHECK(renderer);
    CHECK(resources.scene);
    CHECK(resources.texturesCube);
    PassHandle preTransition = renderer->CreatePass(
        Format("{} Pre-Transition", name), RHIDeviceQueueType::Graphics, 100u, FSetupDefault{},
        [resources](PassHandle, Renderer*, RHICommandList* cmd)
        { resources.scene->BeginDynamicTextureGPU(cmd, TexturePoolKind::ECube, GPUScene::DynamicTextureGPUAccess::UAV); });
    PassHandle update = renderer->CreatePass(
        name, RHIDeviceQueueType::Compute, 100u,
        [resources, preTransition, setup = std::forward<FSetup>(setup)](PassHandle self, Renderer* r) mutable
        {
            r->BindPass(self, preTransition);
            r->BindDescriptorSetWrite(self, "gStorageTexturesCube",
                                      resources.texturesCube->GetStorageDescriptorSetLayout(),
                                      resources.texturesCube->GetDescriptorSetLayout());
            setup(self, r);
        },
        [resources, record = std::forward<FRecord>(record)](PassHandle self, Renderer* r, RHICommandList* cmd) mutable
        {
            r->CmdBindDescriptorSet(self, cmd, "gStorageTexturesCube",
                                    resources.texturesCube->GetStorageDescriptorSet());
            record(self, r, cmd);
        });
    return renderer->CreatePass(
        Format("{} Post-Transition", name), RHIDeviceQueueType::Graphics, 100u,
        [resources, update](PassHandle self, Renderer* r)
        {
            r->BindPass(self, update);
            r->BindDescriptorSetWrite(self, resources.texturesCube->GetStorageDescriptorSetLayout(),
                                      resources.texturesCube->GetDescriptorSetLayout());
        },
        [resources](PassHandle, Renderer*, RHICommandList* cmd)
        { resources.scene->EndDynamicTextureGPU(cmd, TexturePoolKind::ECube, GPUScene::DynamicTextureGPUAccess::UAV); });
}

template <typename FSetup, typename FRecord>
PassHandle BuildGPUSceneRenderToTexturePass(Renderer* renderer, StringView name, RendererResources const& resources,
                                            TextureHandle target, FSetup&& setup, FRecord&& record)
{
    CHECK(renderer);
    CHECK(resources.scene);
    BindlessPool* const pool = target.pool == TexturePoolKind::ECube ? resources.texturesCube : resources.textures2D;
    CHECK(pool);
    RHITexture* texture =
        resources.scene->ResolveDynamicTextureGPU(target, RHITextureUsageBits::RenderTarget);
    CHECK(texture);
    ResourceHandle const targetResource = renderer->CreateResource(Format("{} Target", name), texture);
    RHITextureDimension const rtvDim =
        texture->mDesc.dimension == RHITextureDimension::ECube ? RHITextureDimension::E2DArray : texture->mDesc.dimension;
    RHITextureViewDesc const targetView{
        .format = texture->mDesc.format,
        .dimension = rtvDim,
        .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color, 0, texture->mDesc.mipLevels, 0,
                                                    texture->mDesc.arrayLayers)};
    PassHandle const update = renderer->CreatePass(
        name, RHIDeviceQueueType::Graphics, 100u,
        [pool, targetResource, targetView, setup = std::forward<FSetup>(setup)](PassHandle self, Renderer* r) mutable
        {
            r->BindDescriptorSetWrite(self, pool->GetDescriptorSetLayout());
            r->BindTextureRTV(self, targetResource, targetView);
            setup(self, r);
        },
        [record = std::forward<FRecord>(record)](PassHandle self, Renderer* r, RHICommandList* cmd) mutable
        { record(self, r, cmd); });
    return renderer->CreatePass(
        Format("{} Post-Transition", name), RHIDeviceQueueType::Graphics, 100u,
        [pool, targetResource, texture, update](PassHandle self, Renderer* r)
        {
            r->BindPass(self, update);
            r->BindTextureShaderRead(
                self, targetResource,
                RHIPipelineStageBits::AllGraphics | RHIPipelineStageBits::ComputeShader |
                    RHIPipelineStageBits::RayTracingShader,
                RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color, 0, texture->mDesc.mipLevels, 0,
                                                   texture->mDesc.arrayLayers));
            r->BindDescriptorSetWrite(self, pool->GetDescriptorSetLayout());
            r->MakePassUncullable(self);
        },
        [resources, target](PassHandle, Renderer*, RHICommandList*)
        { resources.scene->CompleteDynamicTextureGPU(target, GPUScene::DynamicTextureGPUAccess::RTV); });
}

struct RasterFrontStatistics
{
    // Fallback counts include cheaper back-layer fragments. Produced counts compute receivers only.
    uint32_t matched, fallback, frontQueries, fallbackQueries, historyAccepted, produced;
};

struct RasterFrontGuides
{
    // Zero is empty. Other values are the frame-local instance index plus one.
    ResourceHandle instance{kInvalidHandle}, primitive{kInvalidHandle}, depth{kInvalidHandle};
    ResourceHandle baseRoughness{kInvalidHandle}, normalMetallicTransmission{kInvalidHandle}, iorCoverage{kInvalidHandle};
    ResourceHandle tiles{kInvalidHandle}, matches{kInvalidHandle}, debug{kInvalidHandle};
    ResourceHandle directDiffuse{kInvalidHandle}, directSpecular{kInvalidHandle}, statistics{kInvalidHandle};
};

// Only omit code when a published scene proves it unnecessary. If the scene changes,
// a graph with extra capabilities remains valid until its next rebuild.
struct PTSceneSpecialization
{
    uint32_t options{};

    static PTSceneSpecialization For(GPUScene const& scene, RendererKind kind)
    {
        PTSceneSpecialization result;
        GSGeometryStats geometry;
        if (kind != RendererKind::Raster && scene.QuerySceneGeometryStats(geometry) == GPUScene::Result::Ready &&
            !geometry.curveInstanceCount)
            result.options |= to_integer(PTCompileOptionsBits::NoCurves);
        GSMaterialStats materials;
        if (kind == RendererKind::Progressive && scene.QuerySceneMaterialStats(materials) == GPUScene::Result::Ready &&
            !materials.subsurfaceCount)
            result.options |= to_integer(PTCompileOptionsBits::NoSubsurface);
        return result;
    }

    [[nodiscard]] bool RequiresRebuild(GPUScene const& scene, RendererKind kind) const
    {
        return options && (options & ~For(scene, kind).options) != 0u;
    }
};

struct RendererOutputs
{
    PTSceneSpecialization ptScene;
    RasterFrontGuides front;
    RHIExtent2D extent{0u, 0u};
    RHIResourceFormat aovFormat{RHIResourceFormat::R16G16B16A16SignedFloat};
    // Unified pre-postprocess outputs.
    ResourceHandle diffuse{kInvalidHandle};
    ResourceHandle specular{kInvalidHandle};
    ResourceHandle depth{kInvalidHandle};
    ResourceHandle instanceID{kInvalidHandle};
    // Nearest visible surface including post-opaque queues, only valid on requested frames.
    ResourceHandle pickDepth{kInvalidHandle}, pickInstanceID{kInvalidHandle};
    // Raster G-buffer for postprocessing. Normals use octahedral world-space XY in [0, 1].
    ResourceHandle baseColorRoughness{kInvalidHandle};
    ResourceHandle normalMetallic{kInvalidHandle};
    // Raw raster trace grid. Diffuse alpha stores distance, specular alpha stores shadow visibility.
    ResourceHandle directDiffuse{kInvalidHandle}, directSpecular{kInvalidHandle};
    ResourceHandle directDebug{kInvalidHandle}; // Full-resolution DIRECT diagnostic.
    // Last two NEE-AT feedback grids. The raster grid follows the shadow resolution.
    TemporalResourceHandle neeATFeedback;
    RHIExtent2D neeATExtent{};
    ResourceHandle debugOutput{kInvalidHandle};
    ResourceHandle globalUBO{kInvalidHandle}; // Camera and scene parameters used by this view.
    ResourceHandle motionVectors{kInvalidHandle}; // Optional RG16F scene motion, shared with postprocessing.
    ResourceHandle reactiveMask{kInvalidHandle}; // Optional R8 UNORM reactivity at the visibility resolution.
    // Optional 3D source/extinction and far-edge radiance/transmittance for diagnostics.
    ResourceHandle fogCells{kInvalidHandle}, fogIntegral{kInvalidHandle};
    FroxelGrid fogGrid{};
    RendererKind kind{RendererKind::Raster};
};

// RG16F, unjittered top-left UV displacement (previous - current). Combines camera motion, keyed instance TRS,
// and opt-in local deformation. Deforming curves use their rasterized DOTS surface.
[[nodiscard]] ResourceHandle BuildGeometryMotionVectors(Renderer* renderer, RendererResources const& gpu,
                                                        RendererOutputs const& view);
