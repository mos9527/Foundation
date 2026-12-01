#include <RenderUtils/PSFullscreen.hpp>
#include <algorithm>
#include "GPUScene.hpp"
#include "PathtracerDenoiser.hpp"
#include "RealtimePathtracer.hpp"

namespace
{
    constexpr size_t kSharcHashEntrySize = sizeof(uint32_t);
    constexpr size_t kSharcAccumulationEntrySize = sizeof(uint32_t) * 4u;
    constexpr size_t kSharcResolvedEntrySize = sizeof(uint32_t) * 4u;
    constexpr uint32_t kSharcMinimumEntries = 16u;

    void BuildGlassHistory(Renderer* renderer, RendererResources const& gpu, RendererUBO const* globals,
                           RendererConfig const& cfg, RendererOutputs& out, ResourceHandle mask,
                           ResourceHandle motionOffset)
    {
        auto const extent = out.extent;
        out.motionVectors = BuildGeometryMotionVectors(renderer, gpu, out);
        RHITextureDesc desc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage |
                                RHITextureUsageBits::TransferSource | RHITextureUsageBits::RenderTarget,
                            .extent = {extent.x, extent.y, 1},
                            .format = out.aovFormat};
        auto diffuseHistory = renderer->CreateTemporalResource("Glass diffuse history", desc);
        auto specularHistory = renderer->CreateTemporalResource("Glass specular history", desc);
        desc.format = RHIResourceFormat::R32Uint;
        desc.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage;
        auto historyID = renderer->CreateTemporalResource("Glass history ID", desc);
        struct Settings
        {
            uint32_t valid, paused;
        };
        renderer->CreatePass(
            "Glass temporal resolve", RHIDeviceQueueType::Graphics, 0u,
            [=](PassHandle pass, Renderer* r)
            {
                auto stage = RHIPipelineStageBits::ComputeShader;
                r->BindShader(pass, RHIShaderStageBits::Compute, "main",
                              r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSGlassLightingHistory.spv"));
                r->BindBufferUniform(pass, out.globalUBO, stage, "globalParams");
                RHITextureViewDesc view{.format = out.aovFormat, .range = RHITextureSubresourceRange::Create()};
                r->BindTextureSRV(pass, out.specular, "currentSpecular", stage, view);
                r->BindTextureSRV(pass, specularHistory.Previous(), "previousSpecular", stage, view);
                r->BindTextureUAV(pass, specularHistory.Current(), "outputSpecular", stage, view);
                r->BindTextureSRV(pass, out.diffuse, "currentDiffuse", stage, view);
                r->BindTextureSRV(pass, diffuseHistory.Previous(), "previousDiffuse", stage, view);
                r->BindTextureUAV(pass, diffuseHistory.Current(), "outputDiffuse", stage, view);
                view.format = RHIResourceFormat::R32Uint;
                r->BindTextureSRV(pass, mask, "glassMask", stage, view);
                r->BindTextureSRV(pass, out.instanceID, "visibleID", stage, view);
                r->BindTextureSRV(pass, historyID.Previous(), "previousID", stage, view);
                r->BindTextureUAV(pass, historyID.Current(), "outputID", stage, view);
                view.format = RHIResourceFormat::R16G16SignedFloat;
                r->BindTextureSRV(pass, out.motionVectors, "surfaceMotion", stage, view);
                r->BindTextureSRV(pass, motionOffset, "glassMotionOffset", stage, view);
                view = {.format = RHIResourceFormat::D32SignedFloat,
                        .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)};
                r->BindTextureSRV(pass, out.depth.Current(), "visibleDepth", stage, view);
                r->BindTextureSRV(pass, out.depth.Previous(), "previousDepth", stage, view);
                r->BindPushConstant(pass, RHIShaderStageBits::Compute, 0, sizeof(Settings));
            },
            [=, initialized = false, epoch = 0u, frame = 0u, caustics = 0u,
             sceneKey = uint64_t{}](PassHandle pass, Renderer* r, RHICommandList* cmd) mutable
            {
                bool paused = cfg.ptRenderPaused && *cfg.ptRenderPaused;
                auto key = gpu.scene->GetReprojectionHistoryKey();
                bool valid = initialized && r->IsPreviousValid(specularHistory) && r->IsPreviousValid(diffuseHistory) &&
                    r->IsPreviousValid(historyID) && r->IsPreviousValid(out.depth) &&
                    (paused ||
                     (epoch == globals->ptDenoiseHistoryEpoch && key == sceneKey &&
                      caustics == globals->traceCaustics && frame + 1 == globals->frameNumber));
                if (!paused || !initialized)
                {
                    epoch = globals->ptDenoiseHistoryEpoch;
                    frame = globals->frameNumber;
                    caustics = globals->traceCaustics;
                    sceneKey = key;
                    initialized = true;
                }
                r->CmdSetPipeline(pass, cmd);
                r->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, 0, Settings{valid, paused});
                r->CmdDispatch(pass, cmd, {extent.x, extent.y, 1});
            });
        out.diffuse = diffuseHistory.Current();
        out.specular = specularHistory.Current();
    }
} // namespace

uint32_t PackCompileOptions(PTSampler sampler, bool forceTextureLOD0, LightSampler lightSamplerMode)
{
    uint32_t options = 0u;
    options |= sampler == PTSampler::PCG;
    options |= forceTextureLOD0 ? to_integer(PTCompileOptionsBits::ForceTextureLOD0) : 0u;
    options |= lightSamplerMode == LightSampler::Uniform ? to_integer(PTCompileOptionsBits::LightSamplerUniform) : 0u;
    return options;
}

void BuildRealtimePathTracerRenderGraph(Renderer* renderer, RendererUBO* globals, RendererResources& gpu,
                                        RendererConfig const& cfg, RendererOutputs& out)
{
    CHECK(renderer);
    CHECK(globals);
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
    auto SharcHashEntries = renderer->CreateResource(
        "SHARC Hash Entries",
        RHIBufferDesc{.usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::TransferDestination,
                      .size = size_t(sharcEntries) * kSharcHashEntrySize});
    auto SharcAccumulation = renderer->CreateResource(
        "SHARC Accumulation",
        RHIBufferDesc{.usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::TransferDestination,
                      .size = size_t(sharcEntries) * kSharcAccumulationEntrySize});
    auto SharcResolved = renderer->CreateResource(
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
    auto Depth = renderer->CreateTemporalResource(
        "Depth",
        RHITextureDesc{.usage = RHITextureUsageBits::DepthStencil | RHITextureUsageBits::SampledImage,
                       .extent = {w, h, 1},
                       .format = RHIResourceFormat::D32SignedFloat});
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
    const uint32_t compileOptions = PackCompileOptions(cfg.ptSampler, cfg.forceTextureLOD0, cfg.lightSamplerMode) |
        (FOUNDATION_WITH_NRD && cfg.ptDenoise ? to_integer(PTCompileOptionsBits::DenoiserGuides) : 0u);
    renderer->CreatePass(
        "SHARC Initialize", RHIDeviceQueueType::Graphics, 0u,
        [=](PassHandle self, Renderer* r)
        {
            r->BindBufferCopyDst(self, SharcHashEntries);
            r->BindBufferCopyDst(self, SharcAccumulation);
            r->BindBufferCopyDst(self, SharcResolved);
        },
        [=, previousCaustics = UINT32_MAX](PassHandle, Renderer* r, RHICommandList* cmd) mutable
        {
            if (previousCaustics == globals->traceCaustics)
                return;
            cmd->FillBuffer(r->DerefResource(SharcHashEntries).Get<RHIBuffer*>(), 0u);
            cmd->FillBuffer(r->DerefResource(SharcAccumulation).Get<RHIBuffer*>(), 0u);
            cmd->FillBuffer(r->DerefResource(SharcResolved).Get<RHIBuffer*>(), 0u);
            previousCaustics = globals->traceCaustics;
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
    ResourceHandle glassMotionOffset = kInvalidHandle;
    if (FOUNDATION_WITH_NRD && cfg.ptDenoise)
        glassMotionOffset = createGuide("Glass virtual motion offset", RHIResourceFormat::R16G16SignedFloat);
    ResourceHandle glassMask = kInvalidHandle;
    if constexpr (FOUNDATION_WITH_NRD)
        glassMask = renderer->CreateResource(
            "Primary glass mask",
            RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                           .extent = {guideExtent.x, guideExtent.y, 1},
                           .format = RHIResourceFormat::R32Uint});
    // Trace writes depth (including misses) for every pixel. Preserve it when tracing is paused.
    String tracePassName =
        Format("{} {}", sharcEnabled ? "SHaRC Query" : "Trace", shaderExecutionReordering ? "SER" : "Compute");
    auto addTrace = [=](bool glass, RendererOutputs target, ResourceHandle targetDepth, RendererOutputs opaque,
                        ResourceHandle opaqueDepth)
    {
        bool ser = shaderExecutionReordering && !glass;
        renderer->CreatePass(
            glass ? "Trace glass after RELAX" : tracePassName.c_str(), RHIDeviceQueueType::Graphics, 0u,
            [=](PassHandle self, Renderer* r)
            {
                const auto pipelineStage =
                    ser ? RHIPipelineStageBits::RayTracingShader : RHIPipelineStageBits::ComputeShader;
                r->BindBufferUniform(self, GlobalUBO, pipelineStage, "globalParams");
                r->BindAccelerationStructureSRV(self, TLAS, pipelineStage, "TLAS");
                const char* shaderPath;
                if (glass)
                    shaderPath = sharcEnabled ? "Data/Shaders/ETraceGlass_1.spv" : "Data/Shaders/ETraceGlass_0.spv";
                else if (sharcEnabled)
                    shaderPath =
                        ser ? "Data/Shaders/EPathTracingRealtime_SER.spv" : "Data/Shaders/EPathTracingRealtime.spv";
                else
                    shaderPath = ser ? "Data/Shaders/EPathTracingRealtime_NoSHARC_SER.spv"
                                     : "Data/Shaders/EPathTracingRealtime_NoSHARC.spv";
                const auto shader = r->GetApplication()->ResolveRelativePathBase(shaderPath);
                if (ser)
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
                    self, target.diffuse, "diffuse", pipelineStage,
                    RHITextureViewDesc{.format = kPathTracerAOVFormat, .range = RHITextureSubresourceRange::Create()});
                r->BindTextureUAV(
                    self, target.specular, "specular", pipelineStage,
                    RHITextureViewDesc{.format = kPathTracerAOVFormat, .range = RHITextureSubresourceRange::Create()});
                r->BindTextureUAV(self, targetDepth, "depth", pipelineStage,
                                  RHITextureViewDesc{.format = RHIResourceFormat::R32SignedFloat,
                                                     .range = RHITextureSubresourceRange::Create()});
                r->BindTextureUAV(self, target.instanceID, "instanceIDBuffer", pipelineStage,
                                  RHITextureViewDesc{.format = RHIResourceFormat::R32Uint,
                                                     .range = RHITextureSubresourceRange::Create()});
                if (glass)
                {
                    RHITextureViewDesc view{.format = kPathTracerAOVFormat,
                                            .range = RHITextureSubresourceRange::Create()};
                    r->BindTextureSRV(self, opaque.diffuse, "opaqueDiffuse", pipelineStage, view);
                    r->BindTextureSRV(self, opaque.specular, "opaqueSpecular", pipelineStage, view);
                    view.format = RHIResourceFormat::R32Uint;
                    r->BindTextureSRV(self, opaque.instanceID, "opaqueID", pipelineStage, view);
                    r->BindTextureSRV(self, glassMask, "glassMask", pipelineStage, view);
                    view.format = RHIResourceFormat::R16G16SignedFloat;
                    r->BindTextureUAV(self, glassMotionOffset, "glassMotionOffset", pipelineStage, view);
                    view.format = RHIResourceFormat::R32SignedFloat;
                    r->BindTextureSRV(self, opaqueDepth, "opaqueDepth", pipelineStage, view);
                }
                else if (FOUNDATION_WITH_NRD)
                {
                    r->BindTextureUAV(
                        self, glassMask, "glassMask", pipelineStage,
                        {.format = RHIResourceFormat::R32Uint, .range = RHITextureSubresourceRange::Create()});
                    RHITextureViewDesc const guideView{.format = kPTDenoiserGuideFormat,
                                                       .range = RHITextureSubresourceRange::Create()};
                    r->BindTextureUAV(self, DenoiserGuides.surface.normalRoughness, "denoiserNormalRoughness",
                                      pipelineStage, {.format = kRelaxNormalFormat, .range = guideView.range});
                    r->BindTextureUAV(self, DenoiserGuides.specularFactor, "denoiserSpecularFactor", pipelineStage,
                                      guideView);
                    r->BindTextureUAV(self, DenoiserGuides.diffuseFactor, "denoiserDiffuseFactor", pipelineStage,
                                      guideView);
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
                    if (ser)
                        cmd->TraceRays(w, h, 1);
                    else
                        cmd->Dispatch((w - 1) / 8 + 1, (h - 1) / 8 + 1, 1);
                    initialized = true;
                }
            });
    };
    out.extent = {w, h};
    out.globalUBO = GlobalUBO;
    out.aovFormat = kPathTracerAOVFormat;
    out.diffuse = Diffuse;
    out.specular = Specular;
    out.depth = Depth;
    out.instanceID = InstanceIDBuffer;
    addTrace(false, out, DepthUAV, {}, kInvalidHandle);
    RenderUtils::createPSDepthCopyPass(renderer, "Copy opaque depth", DepthUAV, Depth.Current(), {w, h});
    if (FOUNDATION_WITH_NRD && cfg.ptDenoise)
    {
        BuildPTDenoisePasses(renderer, gpu, globals, cfg, DenoiserGuides, out);
        const auto opaque = out;
        RHITextureDesc desc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage |
                                RHITextureUsageBits::TransferSource | RHITextureUsageBits::RenderTarget,
                            .extent = {w, h, 1},
                            .format = kPathTracerAOVFormat};
        out.diffuse = renderer->CreateResource("Visible diffuse", desc);
        out.specular = renderer->CreateResource("Visible specular", desc);
        desc.format = RHIResourceFormat::R32Uint;
        out.instanceID = renderer->CreateResource("Visible instance ID", desc);
        desc.format = RHIResourceFormat::R32SignedFloat;
        auto visibleDepth = renderer->CreateResource("Visible depth UAV", desc);
        desc.format = RHIResourceFormat::D32SignedFloat;
        desc.usage = RHITextureUsageBits::DepthStencil | RHITextureUsageBits::SampledImage;
        out.depth = renderer->CreateTemporalResource("Visible depth", desc);
        out.motionVectors = kInvalidHandle;
        addTrace(true, out, visibleDepth, opaque, DepthUAV);
        RenderUtils::createPSDepthCopyPass(renderer, "Copy visible depth", visibleDepth, out.depth.Current(), {w, h});
        if (cfg.ptDenoiseTemporal)
            BuildGlassHistory(renderer, gpu, globals, cfg, out, glassMask, glassMotionOffset);
    }
}
