#include "NEE-AT.hpp"
#include "RealtimePathtracer.hpp"
#include <RenderUtils/PSFullscreen.hpp>
#include <algorithm>
#include "FogVolume.hpp"
#include "Froxel/Grid.hpp"
#include "GPUScene.hpp"
#include "PathtracerDenoiser.hpp"

namespace
{
    constexpr size_t kSharcHashEntrySize = sizeof(uint32_t);
    constexpr size_t kSharcAccumulationEntrySize = sizeof(uint32_t) * 4u;
    constexpr size_t kSharcResolvedEntrySize = sizeof(uint32_t) * 4u;
    constexpr uint32_t kSharcMinimumEntries = 16u;
} // namespace

static uint32_t PackCompileOptions(bool forceTextureLOD0, LightSampler lightSamplerMode)
{
    uint32_t options = 0u;
    options |= forceTextureLOD0 ? to_integer(PTCompileOptionsBits::ForceTextureLOD0) : 0u;
    options |= lightSamplerMode == LightSampler::Uniform ? to_integer(PTCompileOptionsBits::LightSamplerUniform) : 0u;
    return options;
}

void BuildRealtimePathTracerRenderGraph(Renderer* renderer, RendererUBO* globals, RendererResources& gpu,
                                        RendererConfig const& cfg, RendererOutputs& out)
{
    CHECK(renderer);
    CHECK(globals);
    globals->textureAnisotropy = cfg.textureAnisoEnable ? cfg.textureAnisoLevel : 1.0f;
    CHECK(gpu.scene);
    CHECK_MSG(renderer->GetDevice()->GetCapabilities().raytracingInline, "Pathtracer requires Ray Query support");
    out = {};
    out.kind = RendererKind::Realtime;
    globals->accumulatedFrames = 0u;
    RHIExtent2D renderExtent = cfg.renderExtent;
    if (renderExtent.x == 0u || renderExtent.y == 0u)
        renderExtent = renderer->GetSwapchainExtent();
    globals->fbWidth = static_cast<float>(renderExtent.x);
    globals->fbHeight = static_cast<float>(renderExtent.y);
    const bool sharcEnabled = cfg.ptSharc;
    const uint32_t sharcEntries =
        sharcEnabled ? std::max(cfg.ptSharcEntries, kSharcMinimumEntries) : kSharcMinimumEntries;
    globals->sharcEntries = sharcEntries;
    globals->sharcSceneScale = cfg.ptSharcSceneScale;
    globals->sharcRadianceScale = 1000.0f;
    globals->sharcAccumulationFrames = cfg.ptSharcAccumulationFrames;
    globals->sharcStaleFrames = cfg.ptSharcStaleFrames;
    globals->sharcRoughnessThreshold = cfg.ptSharcRoughnessThreshold;
    globals->sharcEnabled = sharcEnabled ? 1u : 0u;
    globals->sharcUpdateDownscale = std::max(cfg.ptSharcUpdateDownscale, 1u);
    auto GlobalUBO = renderer->CreateResource(
        "Global UBO",
        RHIBufferDesc{.usage = RHIBufferUsageBits::TransferDestination | RHIBufferUsageBits::UniformBuffer,
                      .size = sizeof(RendererUBO)});
    renderer->CreatePass(
        "UBO Update", RHIDeviceQueueType::Graphics, 0u,
        [=](PassHandle self, Renderer* r) { r->BindBufferCopyDst(self, GlobalUBO); },
        [=, lastSample = UINT64_MAX](PassHandle, Renderer* r, RHICommandList* cmd) mutable
        {
            auto* ubo = r->DerefResource(GlobalUBO).Get<RHIBuffer*>();
            RendererUBO view = *globals;
            view.rasterCoverageFrame = view.frameNumber; // The fog pass shares raster's geometry shadow query.
            if (gpu.volumeBuffer != kInvalidHandle)
                CullFogVolumes(view, *gpu.scene, cfg.froxel.enabled ? cfg.froxel.range : 0.f);
            gpu.scene->PrepareViewMotionHistory(view, lastSample);
            cmd->UpdateBuffer(ubo, 0, AsBytes(AsSpan(view)));
        });
    CHECK(gpu.tlas != kInvalidHandle && "Pathtracer requires a TLAS to be built/updated from.");
    BuildGPUSceneAccelerationStructureUpdatePass(renderer, gpu);
    if (cfg.lightSamplerMode == LightSampler::BVH)
        BuildGPUSceneLightBVHRefitPasses(renderer, gpu, GlobalUBO);
    ResourceHandle TLAS = gpu.tlas;
    /* Instance and Primitive buffers */
    auto PrimitiveBuffer = gpu.primitiveBuffer;
    auto DynamicPrimitiveBuffer = gpu.dynamicPrimitiveBuffer;
    auto InstanceBuffer = gpu.instanceBuffer;
    auto MaterialBuffer = gpu.materialBuffer;
    auto LightBuffer = gpu.lightBuffer;
    auto EmissiveClusterBuffer = gpu.emissiveClusterBuffer;
    auto LightBVHNodeBuffer = gpu.lightBVHNodeBuffer;
    auto LightBVHLightIndexBuffer = gpu.lightBVHLightIndexBuffer;
    auto LightBVHBitmaskBuffer = gpu.lightBVHBitmaskBuffer;
    auto LightBVHNodeIndexBuffer = gpu.lightBVHNodeIndexBuffer;
    auto TexSampler = renderer->CreateSampler(MakeTextureSamplerDesc(cfg));
    uint32_t w = std::max(renderExtent.x, 1u);
    uint32_t h = std::max(renderExtent.y, 1u);
    auto SharcHashEntries = renderer->CreatePersistentResource(
        "SHARC Hash Entries",
        RHIBufferDesc{.usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::TransferDestination,
                      .size = size_t(sharcEntries) * kSharcHashEntrySize});
    auto SharcAccumulation = renderer->CreatePersistentResource(
        "SHARC Accumulation",
        RHIBufferDesc{.usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::TransferDestination,
                      .size = size_t(sharcEntries) * kSharcAccumulationEntrySize});
    auto SharcResolved = renderer->CreatePersistentResource(
        "SHARC Resolved",
        RHIBufferDesc{.usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::TransferDestination,
                      .size = size_t(sharcEntries) * kSharcResolvedEntrySize});
    constexpr RHIResourceFormat kPathTracerAOVFormat = RHIResourceFormat::R16G16B16A16SignedFloat;
    // AOV buffers
    auto Diffuse = renderer->CreateResource(
        "Diffuse",
        RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage |
                           RHITextureUsageBits::TransferSource | RHITextureUsageBits::RenderTarget,
                       .extent = {w, h, 1},
                       .format = kPathTracerAOVFormat});
    auto Specular = renderer->CreateResource(
        "Specular",
        RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage |
                           RHITextureUsageBits::TransferSource | RHITextureUsageBits::RenderTarget,
                       .extent = {w, h, 1},
                       .format = kPathTracerAOVFormat});
    // PT writes depth as a color UAV; PS-blit to a D32 DSV so consumers match raster.
    auto DepthUAV = renderer->CreateResource(
        "Depth UAV",
        RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                       .extent = {w, h, 1},
                       .format = RHIResourceFormat::R32SignedFloat});
    auto Depth = renderer->CreateResource(
        "Depth",
        RHITextureDesc{.usage = RHITextureUsageBits::DepthStencil | RHITextureUsageBits::SampledImage,
                       .extent = {w, h, 1},
                       .format = RHIResourceFormat::D32SignedFloat});
    const RHIExtent2D maskExtent = cfg.temporalReconstruction ? RHIExtent2D{w, h} : RHIExtent2D{1u, 1u};
    auto reactiveMask = renderer->CreateResource(
        "PT reactive mask", RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                                          .extent = {maskExtent.x, maskExtent.y, 1},
                                          .format = RHIResourceFormat::R8Unorm});
    // Instance ID map: R32_UINT, written every frame on primary hit (no accumulation)
    auto InstanceIDBuffer = renderer->CreateResource(
        "Instance ID Buffer",
        RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                       .extent = {w, h, 1},
                       .format = RHIResourceFormat::R32Uint});
    // Guides come from the same sampled primary hit as the radiance, including lens/alpha sampling.
    // The disabled specialization never writes them; keep small valid descriptor bindings in that case.
    RHIExtent2D const guideExtent = cfg.ptDenoise ? RHIExtent2D{w, h} : RHIExtent2D{1u, 1u};
    auto createGuide = [&](char const* name, RHIResourceFormat format)
    {
        return renderer->CreateResource(
            name, RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                                 .extent = {guideExtent.x, guideExtent.y, 1u},
                                 .format = format});
    };
    PTDenoiserGuides DenoiserGuides{};
    if constexpr (FOUNDATION_WITH_NRD)
    {
        DenoiserGuides = {
            .surface = {.normalRoughness = createGuide("NRD Normal Roughness", kRelaxNormalFormat),
                        .linearDepth = createGuide("PT Guide Linear Depth", kRelaxDepthFormat)},
            .diffuseFactor = createGuide("NRD Diffuse Material Factor", kPTDenoiserGuideFormat),
            .specularFactor = createGuide("NRD Specular Material Factor", kPTDenoiserGuideFormat),
        };
    }
    ResourceHandle EnvMapSampler = renderer->CreateSampler({
        .filter = {RHIDeviceSampler::SamplerDesc::Filter::Linear, RHIDeviceSampler::SamplerDesc::Filter::Linear},
    });
    auto LUTSampler = renderer->CreateSampler({.addressMode = {
                                                   .u = RHIDeviceSampler::SamplerDesc::AddressMode::ClampToEdge,
                                                   .v = RHIDeviceSampler::SamplerDesc::AddressMode::ClampToEdge,
                                                   .w = RHIDeviceSampler::SamplerDesc::AddressMode::ClampToEdge,
                                               }});
    const bool shaderExecutionReordering =
        cfg.ptShaderExecutionReordering && renderer->GetDevice()->GetCapabilities().shaderExecutionReordering;
    uint32_t compileOptions = PackCompileOptions(cfg.forceTextureLOD0, cfg.lightSamplerMode);
    if (cfg.ptNEEAT) compileOptions |= to_integer(PTCompileOptionsBits::NEEAT);
    if (cfg.temporalReconstruction)
        compileOptions |= to_integer(PTCompileOptionsBits::TemporalReconstruction);
    if (FOUNDATION_WITH_NRD && cfg.ptDenoise)
    {
        compileOptions |= to_integer(PTCompileOptionsBits::DenoiserGuides);
        compileOptions |= to_integer(cfg.ptLightingSampling) << kPTLightingSamplingShift;
    }
    renderer->CreatePass(
        "SHARC Initialize", RHIDeviceQueueType::Graphics, 0u,
        [=](PassHandle self, Renderer* r)
        {
            r->BindBufferCopyDst(self, SharcHashEntries);
            r->BindBufferCopyDst(self, SharcAccumulation);
            r->BindBufferCopyDst(self, SharcResolved);
        },
        [=, lastMaterialMip = Optional<int>{}](PassHandle, Renderer* r, RHICommandList* cmd) mutable
        {
            if (lastMaterialMip == globals->ptMaterialMip)
                return;
            cmd->FillBuffer(r->DerefResource(SharcHashEntries).Get<RHIBuffer*>(), 0u);
            cmd->FillBuffer(r->DerefResource(SharcAccumulation).Get<RHIBuffer*>(), 0u);
            cmd->FillBuffer(r->DerefResource(SharcResolved).Get<RHIBuffer*>(), 0u);
            lastMaterialMip = globals->ptMaterialMip;
        });
    if (sharcEnabled)
    {
        renderer->CreatePass(
            "SHARC Update", RHIDeviceQueueType::Graphics, 0u,
            [=](PassHandle self, Renderer* r)
            {
                constexpr auto stage = RHIPipelineStageBits::ComputeShader;
                r->BindBufferUniform(self, GlobalUBO, stage, "globalParams");
                r->BindAccelerationStructureSRV(self, TLAS, stage, "TLAS");
                r->BindShader(
                    self, RHIShaderStageBits::Compute, "ComputeMain",
                    r->GetApplication()->ResolveRelativePathBase("Data/Shaders/EPathTracingRealtime_SHARC_Update.spv"),
                    AsBytes(AsSpan(compileOptions)));
                r->BindBufferStorageRead(self, PrimitiveBuffer, stage, "gPrimBuffer");
                r->BindBufferStorageRead(self, DynamicPrimitiveBuffer, stage, "gDynamicPrimBuffer");
                r->BindBufferStorageRead(self, InstanceBuffer, stage, "gInstances");
                r->BindBufferStorageRead(self, MaterialBuffer, stage, "gMaterials");
                r->BindBufferStorageRead(self, LightBuffer, stage, "gLights");
                r->BindBufferStorageRead(self, EmissiveClusterBuffer, stage, "gEmissiveClusters");
                r->BindBufferStorageRead(self, LightBVHNodeBuffer, stage, "lightBVHNodes");
                r->BindBufferStorageRead(self, LightBVHLightIndexBuffer, stage, "lightBVHLightIndices");
                r->BindBufferStorageRead(self, LightBVHBitmaskBuffer, stage, "lightBVHBitmasks");
                r->BindBufferUnordered(self, SharcHashEntries, stage, "sharcHashEntries");
                r->BindBufferUnordered(self, SharcAccumulation, stage, "sharcAccumulation");
                r->BindBufferUnordered(self, SharcResolved, stage, "sharcResolved");
                r->BindTextureSampler(self, TexSampler, "gTexSampler");
                r->BindTextureSampler(self, LUTSampler, "gLutSampler");
                r->BindTextureSampler(self, EnvMapSampler, "gEnvMapSampler");
                r->BindDescriptorSetRead(self, "gTextures2D", gpu.textures2D->GetDescriptorSetLayout());
            },
            [=](PassHandle self, Renderer* r, RHICommandList* cmd)
            {
                r->CmdSetPipeline(self, cmd);
                r->CmdBindDescriptorSet(self, cmd, "gTextures2D", gpu.textures2D->GetDescriptorSet());
                if (!cfg.ptRenderPaused || !*cfg.ptRenderPaused)
                {
                    const uint32_t updateW = (w + globals->sharcUpdateDownscale - 1u) / globals->sharcUpdateDownscale;
                    const uint32_t updateH = (h + globals->sharcUpdateDownscale - 1u) / globals->sharcUpdateDownscale;
                    r->CmdDispatch(self, cmd, {updateW, updateH, 1u});
                }
            });
        renderer->CreatePass(
            "SHARC Resolve", RHIDeviceQueueType::Graphics, 0u,
            [=](PassHandle self, Renderer* r)
            {
                constexpr auto stage = RHIPipelineStageBits::ComputeShader;
                r->BindBufferUniform(self, GlobalUBO, stage, "globalParams");
                r->BindBufferUnordered(self, SharcHashEntries, stage, "sharcHashEntries");
                r->BindBufferUnordered(self, SharcAccumulation, stage, "sharcAccumulation");
                r->BindBufferUnordered(self, SharcResolved, stage, "sharcResolved");
                r->BindShader(self, RHIShaderStageBits::Compute, "ComputeMain",
                              r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ESharcResolve.spv"));
            },
            [=](PassHandle self, Renderer* r, RHICommandList* cmd)
            {
                if (!cfg.ptRenderPaused || !*cfg.ptRenderPaused)
                {
                    r->CmdSetPipeline(self, cmd);
                    r->CmdDispatch(self, cmd, {sharcEntries, 1u, 1u});
                }
            });
    }
    // Trace writes depth (including misses) for every pixel. Preserve it when tracing is paused.
    LightFeedback feedback(renderer, {w, h}, cfg.ptNEEAT);
    if (cfg.ptNEEAT)
    {
        out.neeATFeedback = feedback.samples;
        out.neeATExtent = feedback.size;
    }
    String tracePassName =
        Format("{} {}", sharcEnabled ? "SHaRC Query" : "Trace", shaderExecutionReordering ? "SER" : "Compute");
    renderer->CreatePass(
        tracePassName.c_str(), RHIDeviceQueueType::Graphics, 0u,
        [=](PassHandle self, Renderer* r)
        {
            const auto pipelineStage = shaderExecutionReordering ? RHIPipelineStageBits::RayTracingShader
                                                                 : RHIPipelineStageBits::ComputeShader;
            feedback.Bind(r, self, shaderExecutionReordering);
            r->BindBufferUniform(self, GlobalUBO, pipelineStage, "globalParams");
            r->BindAccelerationStructureSRV(self, TLAS, pipelineStage, "TLAS");
            const char* shaderPath;
            if (sharcEnabled)
                shaderPath = shaderExecutionReordering ? "Data/Shaders/EPathTracingRealtime_SER.spv"
                                                       : "Data/Shaders/EPathTracingRealtime.spv";
            else
                shaderPath = shaderExecutionReordering ? "Data/Shaders/EPathTracingRealtime_NoSHARC_SER.spv"
                                                       : "Data/Shaders/EPathTracingRealtime_NoSHARC.spv";
            const auto shader = r->GetApplication()->ResolveRelativePathBase(shaderPath);
            if (shaderExecutionReordering)
            {
                r->BindShader(self, RHIShaderStageBits::RayGeneration, "RayGeneration", shader,
                              AsBytes(AsSpan(compileOptions)));
            }
            else
            {
                r->BindShader(self, RHIShaderStageBits::Compute, "ComputeMain", shader,
                              AsBytes(AsSpan(compileOptions)));
            }

            r->BindBufferStorageRead(self, PrimitiveBuffer, pipelineStage, "gPrimBuffer");
            r->BindBufferStorageRead(self, DynamicPrimitiveBuffer, pipelineStage, "gDynamicPrimBuffer");
            r->BindBufferStorageRead(self, InstanceBuffer, pipelineStage, "gInstances");
            r->BindBufferStorageRead(self, MaterialBuffer, pipelineStage, "gMaterials");
            r->BindBufferStorageRead(self, LightBuffer, pipelineStage, "gLights");
            r->BindBufferStorageRead(self, EmissiveClusterBuffer, pipelineStage, "gEmissiveClusters");
            // Sampler
            r->BindTextureSampler(self, TexSampler, "gTexSampler");
            // Light BVH
            r->BindBufferStorageRead(self, LightBVHNodeBuffer, pipelineStage, "lightBVHNodes");
            r->BindBufferStorageRead(self, LightBVHLightIndexBuffer, pipelineStage, "lightBVHLightIndices");
            r->BindBufferStorageRead(self, LightBVHBitmaskBuffer, pipelineStage, "lightBVHBitmasks");
            if (sharcEnabled)
            {
                r->BindBufferStorageRead(self, SharcHashEntries, pipelineStage, "sharcHashEntries");
                r->BindBufferStorageRead(self, SharcResolved, pipelineStage, "sharcResolved");
            }
            r->BindTextureSampler(self, LUTSampler, "gLutSampler");
            // AOVs
            r->BindTextureUAV(
                self, Diffuse, "diffuse", pipelineStage,
                RHITextureViewDesc{.format = kPathTracerAOVFormat, .range = RHITextureSubresourceRange::Create()});
            r->BindTextureUAV(
                self, Specular, "specular", pipelineStage,
                RHITextureViewDesc{.format = kPathTracerAOVFormat, .range = RHITextureSubresourceRange::Create()});
            r->BindTextureUAV(self, DepthUAV, "depth", pipelineStage,
                              RHITextureViewDesc{.format = RHIResourceFormat::R32SignedFloat,
                                                 .range = RHITextureSubresourceRange::Create()});
            r->BindTextureUAV(self, reactiveMask, "reactiveMask", pipelineStage,
                              {.format = RHIResourceFormat::R8Unorm, .range = RHITextureSubresourceRange::Create()});
            r->BindTextureUAV(self, InstanceIDBuffer, "instanceIDBuffer", pipelineStage,
                              RHITextureViewDesc{.format = RHIResourceFormat::R32Uint,
                                                 .range = RHITextureSubresourceRange::Create()});
            if constexpr (FOUNDATION_WITH_NRD)
            {
                RHITextureViewDesc const guideView{.format = kPTDenoiserGuideFormat,
                                                   .range = RHITextureSubresourceRange::Create()};
                r->BindTextureUAV(self, DenoiserGuides.surface.normalRoughness, "denoiserNormalRoughness", pipelineStage,
                                  {.format = kRelaxNormalFormat, .range = guideView.range});
                r->BindTextureUAV(self, DenoiserGuides.specularFactor, "denoiserSpecularFactor", pipelineStage, guideView);
                r->BindTextureUAV(self, DenoiserGuides.diffuseFactor, "denoiserDiffuseFactor", pipelineStage, guideView);
                r->BindTextureUAV(self, DenoiserGuides.surface.linearDepth, "denoiserLinearDepth", pipelineStage,
                                  {.format = kRelaxDepthFormat, .range = RHITextureSubresourceRange::Create()});
            }
            r->BindTextureSampler(self, EnvMapSampler, "gEnvMapSampler");
            r->BindDescriptorSetRead(self, "gTextures2D", gpu.textures2D->GetDescriptorSetLayout());
        },
        [=, initialized = false](PassHandle self, Renderer* r, RHICommandList* cmd) mutable
        {
            // A newly built graph has no previous image, even if the caller is already paused.
            bool const canTrace = !initialized || !cfg.ptRenderPaused || !*cfg.ptRenderPaused;
            if (canTrace)
            {
                r->CmdSetPipeline(self, cmd);
                r->CmdBindDescriptorSet(self, cmd, "gTextures2D", gpu.textures2D->GetDescriptorSet());
                feedback.Begin(r, self, cmd, shaderExecutionReordering, *globals, 0);
                if (shaderExecutionReordering)
                    cmd->TraceRays(w, h, 1);
                else
                    cmd->Dispatch((w - 1) / 8 + 1, (h - 1) / 8 + 1, 1);
                initialized = true;
            }
        });
    feedback.Reduce(renderer, globals, RHIDeviceQueueType::Graphics, cfg.ptRenderPaused);
    RenderUtils::createPSDepthCopyPass(renderer, "Copy Depth UAV to DSV", DepthUAV, Depth, {w, h});
    out.extent = {w, h};
    out.globalUBO = GlobalUBO;
    out.aovFormat = kPathTracerAOVFormat;
    out.diffuse = Diffuse;
    out.specular = Specular;
    out.depth = Depth;
    out.instanceID = InstanceIDBuffer;
    if (cfg.temporalReconstruction)
        out.reactiveMask = reactiveMask;
    if constexpr (FOUNDATION_WITH_NRD)
        BuildPTDenoisePasses(renderer, gpu, globals, cfg, DenoiserGuides, out);
    const ViewFlags debug = ViewFlagsBits::BaseColor | ViewFlagsBits::Normal | ViewFlagsBits::Position |
        ViewFlagsBits::TextureLOD | ViewFlagsBits::SHARCGrid | ViewFlagsBits::SHARCRadiance | ViewFlagsBits::SHARCOccupancy;
    if ((cfg.viewFlags & debug) || gpu.volumeBuffer == kInvalidHandle)
        return;
    if (!cfg.froxel.enabled || !cfg.froxel.lighting || cfg.froxel.slab)
    {
        BuildFogVolumePass(renderer, gpu, cfg, true, out);
        return;
    }

    const auto field = Froxel::Allocate(renderer, out.extent, cfg.froxel);
    const auto grid = field.params.grid;
    RHITextureDesc historyDesc{.dimension = RHITextureDimension::E3D,
                               .usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                               .extent = {grid.width, grid.height, grid.slices},
                               .format = Froxel::View().format};
    const auto direct = renderer->CreateTemporalResource("Froxel direct history", historyDesc);
    const auto gather = renderer->CreateTemporalResource("Froxel gather history", historyDesc);
    struct TracePush
    {
        FroxelPush field;
        uint32_t historyValid;
    };
    renderer->CreatePass(
        "Froxel sampled lighting", RHIDeviceQueueType::Graphics, 0u,
        [=](PassHandle p, Renderer* r)
        {
            constexpr auto stage = RHIPipelineStageBits::ComputeShader;
            r->BindShader(p, RHIShaderStageBits::Compute, "main",
                          r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSFroxelPT.spv"),
                          AsBytes(AsSpan(compileOptions)));
            r->BindBufferUniform(p, GlobalUBO, stage, "globalParams");
            r->BindAccelerationStructureSRV(p, TLAS, stage, "TLAS");
            r->BindBufferStorageRead(p, PrimitiveBuffer, stage, "gPrimBuffer");
            r->BindBufferStorageRead(p, DynamicPrimitiveBuffer, stage, "gDynamicPrimBuffer");
            r->BindBufferStorageRead(p, InstanceBuffer, stage, "gInstances");
            r->BindBufferStorageRead(p, MaterialBuffer, stage, "gMaterials");
            r->BindBufferStorageRead(p, LightBuffer, stage, "gLights");
            r->BindBufferStorageRead(p, EmissiveClusterBuffer, stage, "gEmissiveClusters");
            r->BindBufferStorageRead(p, LightBVHNodeBuffer, stage, "lightBVHNodes");
            r->BindBufferStorageRead(p, LightBVHLightIndexBuffer, stage, "lightBVHLightIndices");
            r->BindBufferStorageRead(p, SharcHashEntries, stage, "sharcHashEntries");
            r->BindBufferStorageRead(p, SharcResolved, stage, "sharcResolved");
            r->BindBufferStorageRead(p, gpu.volumeBuffer, stage, "fogInstances");
            r->BindTextureSampler(p, TexSampler, "gTexSampler");
            r->BindTextureSampler(p, EnvMapSampler, "gEnvMapSampler");
            r->BindTextureSampler(p, LUTSampler, "gLutSampler");
            r->BindTextureSampler(p, field.sampler, "fogSampler");
            r->BindDescriptorSetRead(p, "gTextures2D", gpu.textures2D->GetDescriptorSetLayout());
            r->BindDescriptorSetRead(p, "gTextures3D", gpu.textures3D->GetDescriptorSetLayout());
            r->BindTextureSRV(p, direct.Previous(), "previousDirect", stage, Froxel::View());
            r->BindTextureSRV(p, gather.Previous(), "previousGather", stage, Froxel::View());
            r->BindTextureUAV(p, direct.Current(), "currentDirect", stage, Froxel::View());
            r->BindTextureUAV(p, gather.Current(), "currentGather", stage, Froxel::View());
            r->BindTextureUAV(p, field.cells, "fogCells", stage, Froxel::View());
            r->BindPushConstant(p, RHIShaderStageBits::Compute, 0, sizeof(TracePush));
        },
        [=, lastKey = uint64_t{}, lastFrame = UINT32_MAX, epoch = UINT32_MAX,
         projection = UINT32_MAX](PassHandle p, Renderer* r, RHICommandList* cmd) mutable
        {
            const auto key = gpu.scene->GetReprojectionHistoryKey();
            bool valid = r->IsPreviousValid(direct) && r->IsPreviousValid(gather) && key == lastKey &&
                globals->frameNumber == lastFrame + 1 && globals->ptDenoiseHistoryEpoch == epoch &&
                globals->cameraProjection == projection;
            lastKey = key;
            lastFrame = globals->frameNumber;
            projection = globals->cameraProjection;
            epoch = globals->ptDenoiseHistoryEpoch;
            r->CmdSetPipeline(p, cmd);
            r->CmdBindDescriptorSet(p, cmd, "gTextures2D", gpu.textures2D->GetDescriptorSet());
            r->CmdBindDescriptorSet(p, cmd, "gTextures3D", gpu.textures3D->GetDescriptorSet());
            bool paused = cfg.ptRenderPaused && *cfg.ptRenderPaused;
            r->CmdSetPushConstant(p, cmd, RHIShaderStageBits::Compute, 0,
                                  TracePush{field.params, valid ? (paused ? 2u : 1u) : 0u});
            r->CmdDispatch(p, cmd, {grid.width, grid.height, grid.slices});
        });
    auto input = out;
    AllocateFogOutputs(renderer, out);
    Froxel::Integrate(renderer, GlobalUBO, field);
    Froxel::Composite(renderer, input, out, field);
}
