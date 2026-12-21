#include "Rasterizer.hpp"
#include <RenderUtils/CSClearBuffer.hpp>
#include <RenderUtils/CSMipGeneration.hpp>
#include <RenderUtils/PSFullscreen.hpp>
#include <algorithm>
#include "FogVolume.hpp"
#include "GPUScene.hpp"
#include "Rasterizer/GTAO.hpp"
#include "Rasterizer/ProbeLighting.hpp"
#include "Rasterizer/RTScreenLighting.hpp"
#include "Rasterizer/TAA.hpp"
#include "Rasterizer/Transparency.hpp"
#include "Shaders/RasterParams.h"
using namespace Foundation;
using namespace RenderUtils;

constexpr size_t kMeshWorkGroupSize = 64;
constexpr size_t kMaxMeshletCount = 1e6;
constexpr size_t kMaxMeshletTaskWorkCount = kMaxMeshletCount / kMeshWorkGroupSize;
constexpr size_t kMaxInstanceCount = 65536;
const ViewFlags kDisableRTBuildFlags = ViewFlagsBits::Overdraw | ViewFlagsBits::Meshlet | ViewFlagsBits::BaseColor |
    ViewFlagsBits::Normal | ViewFlagsBits::Position | ViewFlagsBits::LightTiles | ViewFlagsBits::TextureLOD |
    ViewFlagsBits::LightmapUnlit | ViewFlagsBits::LightmapLightingOnly;
const RHIResourceFormat kGBufferNormalFormat = RHIResourceFormat::A2B10G10R10Unorm;

static ResourceHandle BuildScreenHiZ(Renderer* renderer, RHIExtent2D extent,
                                     ResourceHandle depth, ResourceHandle globals, bool screenTrace, PassHandle directTrace)
{
    // One SPD workgroup covers 64x64 source pixels and produces six reduced levels.
    // Align the allocation so the final partial tile survives every native texture mip.
    constexpr uint32_t tileSize = 64;
    constexpr uint32_t mipLevels = kScreenHiZMipLevels;
    RHIExtent2D groups{(extent.x + tileSize - 1) / tileSize, (extent.y + tileSize - 1) / tileSize};
    auto pyramid = renderer->CreateResource("Screen-space linear Hi-Z",
        RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                       .extent = {groups.x * tileSize, groups.y * tileSize, 1},
                       .format = RHIResourceFormat::R32SignedFloat, .mipLevels = mipLevels});
    renderer->CreatePass("Screen-space linear Hi-Z SPD",
        screenTrace ? RHIDeviceQueueType::Graphics : RHIDeviceQueueType::Compute, 0u,
        [=](PassHandle pass, Renderer* r)
        {
            // Without screen traces, issue direct lighting first on the shared compute queue.
            if (!screenTrace && directTrace != kInvalidHandle && r->IsAsyncComputeEnabled())
                r->BindPass(pass, directTrace);
            constexpr auto stage = RHIPipelineStageBits::ComputeShader;
            r->BindShader(pass, RHIShaderStageBits::Compute, "main",
                          r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSScreenHiZ.spv"));
            r->BindBufferUniform(pass, globals, stage, "globalParams");
            r->BindTextureSRV(pass, depth, "sourceDepth", stage,
                {.format = RHIResourceFormat::D32SignedFloat,
                 .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
            for (uint32_t mip = 0; mip < mipLevels; ++mip)
                r->BindTextureUAV(pass, pyramid, "depthMips", stage,
                    {.format = RHIResourceFormat::R32SignedFloat,
                     .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color, mip, 1)});
            r->BindPushConstant(pass, RHIShaderStageBits::Compute, 0, sizeof(extent));
        },
        [=](PassHandle pass, Renderer* r, RHICommandList* cmd)
        {
            r->CmdSetPipeline(pass, cmd);
            r->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, 0, extent);
            cmd->Dispatch(groups.x, groups.y, 1);
        });
    return pyramid;
}

void BuildRasterRenderGraph(Renderer* renderer, RendererUBO* globals, RendererResources& gpu, RendererConfig const& cfg,
                            RendererOutputs& out, Span<const RasterFeature> features, ResourceHandle* sceneColor)
{
    CHECK(renderer);
    CHECK(globals);
    globals->textureAnisotropy = cfg.textureAnisoEnable ? cfg.textureAnisoLevel : 1.0f;
    CHECK(gpu.scene);
    bool const disableRT =
        (cfg.viewFlags & kDisableRTBuildFlags) || (cfg.probeDebug && gpu.probeVolumeBuffer != kInvalidHandle);
    bool const forward = cfg.transparency != RasterTransparency::Stochastic && !disableRT &&
        !(cfg.froxel.display && gpu.volumeBuffer != kInvalidHandle);
    bool const hasMeshShaders = renderer->GetDevice()->GetCapabilities().meshShaders;
    bool const temporalCoverage = cfg.temporalReconstruction || std::any_of(features.begin(), features.end(), [](RasterFeature const& feature)
    {
        return feature.callback == TAAFeatureCallback && feature.SupportsRenderer(RendererKind::Raster);
    });
    out = {};
    // FSR's external surfaces require FP16, and world positions can be negative.
    const bool packedHDR = renderer->GetDevice()->GetCapabilities().packedHDRStorage &&
                           !cfg.temporalReconstruction && !(cfg.viewFlags & ViewFlagsBits::Position);
    if (packedHDR)
        out.aovFormat = RHIResourceFormat::B10G11R11Ufloat;
    if (sceneColor)
        *sceneColor = kInvalidHandle;
    RHIExtent2D renderExtent = cfg.renderExtent;
    if (renderExtent.x == 0u || renderExtent.y == 0u)
        renderExtent = renderer->GetSwapchainExtent();
    globals->fbWidth = static_cast<float>(renderExtent.x);
    globals->fbHeight = static_cast<float>(renderExtent.y);
    globals->rasterMinLightTileIncidentEnergy = std::max(cfg.rasterMinLightTileIncidentEnergy, 0.0f);
    /* UBO for everyone */
    auto GlobalUBO = renderer->CreateResource(
        "Global UBO",
        RHIBufferDesc{.usage = RHIBufferUsageBits::TransferDestination | RHIBufferUsageBits::UniformBuffer,
                      .size = sizeof(RendererUBO)});
    /* Instance and Primitive buffers */
    bool hasTLAS = gpu.tlas != kInvalidHandle;
    ResourceHandle TLAS = gpu.tlas;
    auto PrimitiveBuffer = gpu.primitiveBuffer;
    auto DynamicPrimitiveBuffer = gpu.dynamicPrimitiveBuffer;
    auto InstanceBuffer = gpu.instanceBuffer;
    auto MaterialBuffer = gpu.materialBuffer;
    auto LightBuffer = gpu.lightBuffer;
    /* Indirect Task Buffers (mesh-shader path) */
    using enum RHIBufferUsageBits;
    const bool cullOcclusion = cfg.cullFlags & CullFlagsBits::Occlusion;
    struct MeshletDrawArgs
    {
        ResourceHandle counter = kInvalidHandle;
        ResourceHandle dispatch = kInvalidHandle;
    };
    ResourceHandle IndirectTasks = kInvalidHandle;
    ResourceHandle IndirectTaskCounter = kInvalidHandle;
    ResourceHandle IndirectTaskDispatch = kInvalidHandle;
    ResourceHandle IndirectMeshlets = kInvalidHandle;
    MeshletDrawArgs earlyDraw, lateDraw;
    ResourceHandle Visibility = kInvalidHandle;
    ResourceHandle OccludedInstances = kInvalidHandle;
    ResourceHandle OccludedInstanceCounter = kInvalidHandle;
    ResourceHandle OccludedInstanceDispatch = kInvalidHandle;
    if (hasMeshShaders)
    {
        IndirectTasks =
            renderer->CreateResource("Indirect Meshlet Cull CS Buffer", // Instance IDs -> Task Work
                                     RHIBufferDesc{.usage = IndirectBuffer | StorageBuffer,
                                                   .size = sizeof(MeshletTaskWork) * kMaxMeshletTaskWorkCount});
        IndirectTaskCounter = renderer->CreateResource(
            "Indirect Meshlet Cull CS Counter",
            RHIBufferDesc{.usage = IndirectBuffer | StorageBuffer | TransferDestination, .size = sizeof(int)});
        // vvv Used to launch the actual culling CS
        IndirectTaskDispatch =
            renderer->CreateResource("Indirect Meshlet Cull CS Dispatch",
                                     RHIBufferDesc{.usage = IndirectBuffer | StorageBuffer | TransferDestination,
                                                   .size = sizeof(MeshletTaskDispatch)});
        IndirectMeshlets = renderer->CreateResource(
            "Indirect Draw MS Buffer", // Task Work -> UINT2 Meshlet IDs [x: Meshlet, y: Instance]
            RHIBufferDesc{.usage = IndirectBuffer | StorageBuffer | TransferDestination,
                          .size = 2 * sizeof(int) * kMaxMeshletCount});
        // Separate arguments let us reset both stages up front while reusing the meshlet list.
        auto createDrawArgs = [=](uint32_t stage)
        {
            return MeshletDrawArgs{
                .counter = renderer->CreateResource(
                    Format("Indirect Draw MS Counter [Stage {}]", stage),
                    RHIBufferDesc{.usage = StorageBuffer | TransferDestination, .size = sizeof(uint32_t)}),
                .dispatch = renderer->CreateResource(
                    Format("Indirect Draw MS Dispatch [Stage {}]", stage),
                    RHIBufferDesc{.usage = IndirectBuffer | StorageBuffer | TransferDestination,
                                  .size = sizeof(MeshletTaskDispatch)})};
        };
        earlyDraw = createDrawArgs(1);
        if (cullOcclusion)
            lateDraw = createDrawArgs(2);
        // We pack meshlet visibility in uint32 bitmaps
        Visibility = renderer->CreateResource("Visibility Buffer",
                                              RHIBufferDesc{.usage = StorageBuffer | TransferDestination,
                                                            .size = AlignUp(kMaxMeshletCount, 32) / 32 * sizeof(uint32_t)});
        OccludedInstances = renderer->CreateResource(
            "Occluded Instances", RHIBufferDesc{.usage = StorageBuffer, .size = sizeof(uint32_t) * kMaxInstanceCount});
        OccludedInstanceCounter = renderer->CreateResource(
            "Occluded Instance Counter",
            RHIBufferDesc{.usage = StorageBuffer | TransferDestination, .size = sizeof(uint32_t)});
        OccludedInstanceDispatch =
            renderer->CreateResource("Occluded Instance Dispatch",
                                     RHIBufferDesc{.usage = IndirectBuffer | StorageBuffer | TransferDestination,
                                                   .size = sizeof(MeshletTaskDispatch)});
    }

    const ResourceHandle cullInitBuffers[] = {
        IndirectTaskCounter, IndirectTaskDispatch, OccludedInstanceCounter, OccludedInstanceDispatch,
        earlyDraw.counter, earlyDraw.dispatch, lateDraw.counter, lateDraw.dispatch};
    const bool normalizeReflections = gpu.probeVolumeBuffer != kInvalidHandle && !cfg.probeDebug && gpu.scene->HasNormalizedReflections();
    // NOTE: Lambda captures
    // NONE of the handle values outlive the renderer. Therefore, ALWAYS capture by value.
    renderer->CreatePass(
        "UBO Update & Init", RHIDeviceQueueType::Graphics, 0u,
        [=](PassHandle self, Renderer* r)
        {
            r->BindBufferCopyDst(self, GlobalUBO);
            for (auto buffer : cullInitBuffers)
                if (buffer != kInvalidHandle)
                    r->BindBufferCopyDst(self, buffer);
        },
        [=, lastSample = UINT64_MAX](PassHandle, Renderer* r, RHICommandList* cmd) mutable
        {
            auto* ubo = r->DerefResource(GlobalUBO).Get<RHIBuffer*>();
            RendererUBO view = *globals;
            view.dbgViewFlags = cfg.viewFlags;
            if (gpu.probeVolumeBuffer == kInvalidHandle)
                view.probeVolumes = {};
            view.reflectionNormalization = normalizeReflections;
            view.rasterCoverageFrame = temporalCoverage ? view.frameNumber : 0u;
            view.rasterPackedHDR = packedHDR;
            view.rasterTransparency = forward ? uint32_t(cfg.transparency) : 0u;
            gpu.scene->PrepareViewMotionHistory(view, lastSample);
            cmd->UpdateBuffer(ubo, 0, AsBytes(AsSpan(view)));
            for (auto buffer : cullInitBuffers)
                if (buffer != kInvalidHandle)
                    cmd->FillBuffer(r->DerefResource(buffer).Get<RHIBuffer*>(), 0u);
        });
    bool const hasInlineRT = hasTLAS && renderer->GetDevice()->GetCapabilities().raytracingInline;
    bool useRTShadows = (cfg.viewFlags & ViewFlagsBits::EnableRasterRTShadows) && !disableRT && hasInlineRT;
    bool useScreenReflections = (cfg.viewFlags & ViewFlagsBits::EnableRasterRTScreenReflections) && !disableRT &&
        cfg.rasterReflectionStrength > 0.f;
    // Screen hits replace a weighted share of local ambient. Misses retain the probe or sky fallback.
    const bool lightmapped = cfg.viewFlags & ViewFlagsBits::RasterLightmap;
    bool useScreenIndirect = !lightmapped && (cfg.viewFlags & ViewFlagsBits::EnableRasterRTScreenIndirect) &&
        cfg.rasterIndirectStrength > 0.f && !disableRT;
    uint32_t lightingViewFlags = cfg.viewFlags;
    if (!useRTShadows)
        lightingViewFlags &= ~to_integer(ViewFlagsBits::EnableRasterRTShadows);
    if (!useScreenReflections)
        lightingViewFlags &= ~to_integer(ViewFlagsBits::EnableRasterRTScreenReflections);
    ViewFlags gbufferViewFlags = cfg.viewFlags;
    if (cfg.forceTextureLOD0)
        gbufferViewFlags |= ViewFlagsBits::ForceTextureLOD0;
    uint32_t gbufferFlags = gbufferViewFlags;
    /* Meshlet Drawing */
    uint32_t w = std::max(renderExtent.x, 16u);
    uint32_t h = std::max(renderExtent.y, 16u);
    auto Depth = renderer->CreateResource(
        "Depth",
        RHITextureDesc{.usage = RHITextureUsageBits::DepthStencil | RHITextureUsageBits::SampledImage,
                       .extent = {w, h, 1},
                       .format = RHIResourceFormat::D32SignedFloat});
    // Half-res as we start downsampling from mip 1
    uint32_t HIZWidth = 1u << glm::log2(w / 2), HIZHeight = 1u << glm::log2(h / 2);
    if (HIZWidth * 2 < w)
        HIZWidth *= 2;
    if (HIZHeight * 2 < h)
        HIZHeight *= 2;
    HIZWidth /= 2, HIZHeight /= 2;
    const uint32_t HIZMips = std::min(glm::log2(std::max(HIZWidth, HIZHeight)) + 1u, 12u);
    const uint32_t HIZMaxDimension = 1u << (HIZMips - 1);
    while (HIZWidth > HIZMaxDimension)
        HIZWidth >>= 1;
    while (HIZHeight > HIZMaxDimension)
        HIZHeight >>= 1;
    globals->hizWidth = HIZWidth, globals->hizHeight = HIZHeight, globals->hizLevels = HIZMips;
    RHIDeviceSampler::SamplerDesc HIZSamplerDesc{
        .addressMode = {.u = RHIDeviceSampler::SamplerDesc::AddressMode::ClampToEdge,
                        .v = RHIDeviceSampler::SamplerDesc::AddressMode::ClampToEdge,
                        .w = RHIDeviceSampler::SamplerDesc::AddressMode::ClampToEdge},
        .mipmap = {.mipmapMode = RHIDeviceSampler::SamplerDesc::Mipmap::Nearest},
        .reduction = RHIDeviceSampler::SamplerDesc::Reduction::Min};
    auto HIZSampler = renderer->CreateSampler(HIZSamplerDesc);
    auto TexSampler = renderer->CreateSampler(MakeTextureSamplerDesc(cfg));
    auto HIZ = renderer->CreateTemporalResource(
        "HIZ",
        RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                       .extent = {HIZWidth, HIZHeight, 1},
                       .format = RHIResourceFormat::R32SignedFloat,
                       .mipLevels = HIZMips});
    if (hasMeshShaders)
    {
        renderer->CreatePass(
            "Indirect Meshlet Cull Generation", RHIDeviceQueueType::Graphics, 0u,
            [=](PassHandle self, Renderer* r)
            {
                uint32_t flags = cfg.cullFlags;
                r->BindShader(self, RHIShaderStageBits::Compute, "main",
                              r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSCullInstances.spv"),
                              AsBytes(AsSpan(flags)));
                r->BindBufferUniform(self, GlobalUBO, RHIPipelineStageBits::ComputeShader, "globalParams");
                r->BindBufferStorageRead(self, InstanceBuffer, RHIPipelineStageBits::ComputeShader, "instances");
                r->BindBufferStorageRead(self, PrimitiveBuffer, RHIPipelineStageBits::ComputeShader, "primitive");
                r->BindBufferUnordered(self, IndirectTasks, RHIPipelineStageBits::ComputeShader, "outTasks");
                r->BindBufferUnordered(self, IndirectTaskCounter, RHIPipelineStageBits::ComputeShader, "outTasksCounter");
                r->BindBufferUnordered(self, IndirectTaskDispatch, RHIPipelineStageBits::ComputeShader, "outTasksDispatch");
                r->BindBufferUnordered(self, OccludedInstanceCounter, RHIPipelineStageBits::ComputeShader,
                                       "occludedInstancesCounter");
                r->BindBufferUnordered(self, OccludedInstances, RHIPipelineStageBits::ComputeShader,
                                       "occludedInstances");
                r->BindBufferUnordered(self, OccludedInstanceDispatch, RHIPipelineStageBits::ComputeShader,
                                       "occludedInstancesDispatch");
                r->BindBufferUnordered(self, Visibility, RHIPipelineStageBits::ComputeShader, "visibility");
                r->BindTextureSampler(self, HIZSampler, "hizSampler");
                r->BindTextureSRV(self, HIZ.Previous(), "hiz", RHIPipelineStageBits::ComputeShader,
                                  RHITextureViewDesc{.format = RHIResourceFormat::R32SignedFloat,
                                                     .range = RHITextureSubresourceRange::Create(
                                                         RHITextureAspectFlagBits::Color, 0, HIZMips)});
            },
            [=](PassHandle self, Renderer* r, RHICommandList* cmd)
            {
                CHECK_MSG(globals->instances.count <= kMaxInstanceCount,
                          "Raster instance culling supports at most {} instances", kMaxInstanceCount);
                r->CmdSetPipeline(self, cmd);
                r->CmdDispatch(self, cmd, {globals->instances.count, 1, 1});
            });
    }
    auto OverdrawBuffer = renderer->CreateResource("Overdraw Buffer",
                                                   RHITextureDesc{.usage = RHITextureUsageBits::RenderTarget |
                                                                      RHITextureUsageBits::StorageImage |
                                                                      RHITextureUsageBits::SampledImage,
                                                                  .extent = {w, h, 1},
                                                                  .format = RHIResourceFormat::R32Uint});
    auto GBufferRT0 = renderer->CreateResource("GBuffer 0",
                                               RHITextureDesc{.usage = RHITextureUsageBits::RenderTarget |
                                                                  RHITextureUsageBits::TransferSource |
                                                                  RHITextureUsageBits::StorageImage |
                                                                  RHITextureUsageBits::SampledImage,
                                                              .extent = {w, h, 1},
                                                              .format = RHIResourceFormat::R8G8B8A8Unorm});
    auto GBufferRT1 = renderer->CreateResource(
        "GBuffer 1",
        RHITextureDesc{.usage = RHITextureUsageBits::RenderTarget | RHITextureUsageBits::StorageImage |
                           RHITextureUsageBits::SampledImage,
                       .extent = {w, h, 1},
                       .format = kGBufferNormalFormat});
    auto GBufferRT2 = renderer->CreateResource("GBuffer 2",
                                               RHITextureDesc{.usage = RHITextureUsageBits::RenderTarget |
                                                                  RHITextureUsageBits::StorageImage |
                                                                  RHITextureUsageBits::SampledImage,
                                                              .extent = {w, h, 1},
                                                              .format = RHIResourceFormat::B10G11R11Ufloat});
    // Instance ID map: R32_UINT, one uint per pixel storing the absolute instance index.
    // ~0u means "no object" (cleared each frame).
    auto InstanceIDBuffer = renderer->CreateResource(
        "Instance ID Buffer",
        RHITextureDesc{.usage = RHITextureUsageBits::RenderTarget | RHITextureUsageBits::SampledImage,
                       .extent = {w, h, 1},
                       .format = RHIResourceFormat::R32Uint});
    auto ReduceBuffer = renderer->CreateResource(
        "Reduced Values", RHIBufferDesc{.usage = StorageBuffer | TransferDestination, .size = sizeof(uint32_t) * 256});
    if (cfg.viewFlags & ViewFlagsBits::Overdraw)
    {
        renderer->CreatePass(
            "Clear Overdraw+Reduce Buffer", RHIDeviceQueueType::Compute, 0u,
            [=](PassHandle self, Renderer* r)
            {
                r->BindTextureUAV(self, OverdrawBuffer, "texture", RHIPipelineStageBits::ComputeShader,
                                  {.format = RHIResourceFormat::R32Uint,
                                   .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color)});
                r->BindShader(self, RHIShaderStageBits::Compute, "main",
                              r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSOverdrawClear.spv"));
                r->BindPushConstant(self, RHIShaderStageBits::Compute, 0, sizeof(CSClearBufferData));
                r->BindBufferCopyDst(self, ReduceBuffer);
            },
            [=](PassHandle self, Renderer* r, RHICommandList* cmd)
            {
                auto* reduceBuffer = r->DerefResource(ReduceBuffer).Get<RHIBuffer*>();
                cmd->FillBuffer(reduceBuffer, 0u);
                RHIExtent2D wh{w, h};
                CSClearBufferData cdata{float4{}, wh.x, wh.y};
                r->CmdSetPipeline(self, cmd);
                r->CmdSetPushConstant(self, cmd, RHIShaderStageBits::Compute, 0, cdata);
                r->CmdDispatch(self, cmd, {cdata.w, cdata.h, 1});
            });
    }
    /* Main Pass */
    {
        auto SetRasterFlagsCommon = [=](PassHandle self, Renderer* r)
        {
            RHIPipelineState::PipelineStateDesc::Rasterizer rastDesc{};
            RHIPipelineState::PipelineStateDesc::DepthStencil dsDesc{};
            if (cfg.cullFlags & CullFlagsBits::Backface)
                rastDesc.cullMode = RHIPipelineState::PipelineStateDesc::Rasterizer::CullBack;
            else
                rastDesc.cullMode = RHIPipelineState::PipelineStateDesc::Rasterizer::CullNone;
            r->PassSetRasterizerFlags(self, rastDesc, dsDesc);
        };
        auto AddMeshletStage = [=](bool early)
        {
            const auto draw = early ? earlyDraw : lateDraw;
            // Instance -> Meshlet Tasks
            // Note that we don't actually use Task Shaders - for inexplicable reasons described
            // in ECSCullMeshlets.
            renderer->CreatePass(
                early ? "Indirect Meshlet Cull Dispatch [Stage 1]" : "Indirect Meshlet Cull Dispatch [Stage 2]",
                RHIDeviceQueueType::Graphics, 0u,
                [=](PassHandle self, Renderer* r)
                {
                    uint32_t flags = cfg.cullFlags;
                    if (early)
                        flags |= to_integer(CullFlagsBits::StageEarly);
                    else
                        flags |= to_integer(CullFlagsBits::StageLate);
                    r->BindShader(self, RHIShaderStageBits::Compute, "main",
                                  r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSCullMeshlets.spv"), AsBytes(AsSpan(flags)));
                    r->BindBufferUniform(self, GlobalUBO, RHIPipelineStageBits::ComputeShader, "globalParams");
                    r->BindBufferIndirectRead(self, IndirectTaskDispatch);
                    r->BindBufferStorageRead(self, InstanceBuffer, RHIPipelineStageBits::ComputeShader, "instances");
                    r->BindBufferStorageRead(self, PrimitiveBuffer, RHIPipelineStageBits::ComputeShader, "primitive");
                    r->BindBufferUnordered(self, Visibility, RHIPipelineStageBits::ComputeShader, "visibility");
                    r->BindBufferUnordered(self, IndirectTaskCounter, RHIPipelineStageBits::ComputeShader,
                                           "inTasksCounter");
                    r->BindBufferUnordered(self, IndirectTasks, RHIPipelineStageBits::ComputeShader, "inTasks");
                    r->BindBufferUnordered(self, draw.counter, RHIPipelineStageBits::ComputeShader,
                                           "outMeshletCounter");
                    r->BindBufferUnordered(self, IndirectMeshlets, RHIPipelineStageBits::ComputeShader,
                                           "outMeshletIndices");
                    r->BindBufferUnordered(self, draw.dispatch, RHIPipelineStageBits::ComputeShader,
                                           "outMeshletDispatches");
                    r->BindTextureSampler(self, HIZSampler, "hizSampler");
                    r->BindTextureSRV(self, early ? HIZ.Previous() : HIZ.Current(), "hiz",
                                      RHIPipelineStageBits::ComputeShader,
                                      RHITextureViewDesc{.format = RHIResourceFormat::R32SignedFloat,
                                                         .range = RHITextureSubresourceRange::Create(
                                                             RHITextureAspectFlagBits::Color, 0, HIZMips)});
                },
                [=](PassHandle self, Renderer* r, RHICommandList* cmd)
                {
                    r->CmdSetPipeline(self, cmd);
                    auto* dispatchBuffer = r->DerefResource(IndirectTaskDispatch).Get<RHIBuffer*>();
                    cmd->DispatchIndirect(dispatchBuffer, 0);
                });
            renderer->CreatePass(
                early ? "Main [Stage 1]" : "Main [Stage 2]", RHIDeviceQueueType::Graphics, 0u,
                [=](PassHandle self, Renderer* r)
                {
                    // This is what we could've had instead of a separate culling dispatch.
                    // It should. But it doesn't.
                    // r->BindShader(self, RHIShaderStageBits::Task, "main",
                    // r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ETSMeshletCull.spv"), AsBytes(AsSpan(TSFlags)));
                    r->BindShader(self, RHIShaderStageBits::Mesh, "main", r->GetApplication()->ResolveRelativePathBase("Data/Shaders/EMSBasic.spv"));
                    r->BindShader(self, RHIShaderStageBits::Fragment, "main",
                                  r->GetApplication()->ResolveRelativePathBase("Data/Shaders/EPSGBuffer.spv"), AsBytes(AsSpan(gbufferFlags)));
                    r->BindBufferUniform(self, GlobalUBO, RHIPipelineStageBits::AllGraphics, "globalParams");
                    r->BindBufferStorageRead(self, PrimitiveBuffer, RHIPipelineStageBits::AllGraphics, "primitive");
                    r->BindBufferStorageRead(self, InstanceBuffer, RHIPipelineStageBits::AllGraphics, "instances");
                    r->BindBufferStorageRead(self, MaterialBuffer, RHIPipelineStageBits::AllGraphics, "materials");
                    r->BindBufferStorageRead(self, draw.counter, RHIPipelineStageBits::AllGraphics,
                                             "inMeshletCounter");
                    r->BindBufferStorageRead(self, IndirectMeshlets, RHIPipelineStageBits::AllGraphics,
                                             "inMeshletIndices");
                    r->BindTextureRTV(self, GBufferRT0,
                                      {.format = RHIResourceFormat::R8G8B8A8Unorm,
                                       .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color)});
                    r->BindTextureRTV(self, GBufferRT1,
                                      {.format = kGBufferNormalFormat,
                                       .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color)});
                    r->BindTextureRTV(self, GBufferRT2,
                                      {.format = RHIResourceFormat::B10G11R11Ufloat,
                                       .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color)});
                    r->BindTextureRTV(self, InstanceIDBuffer,
                                      {.format = RHIResourceFormat::R32Uint,
                                       .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color)});
                    r->BindTextureUAV(self, OverdrawBuffer, "overdraw", RHIPipelineStageBits::FragmentShader,
                                      {.format = RHIResourceFormat::R32Uint,
                                       .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color)});
                    r->BindTextureDSV(self, Depth,
                                      {.format = RHIResourceFormat::D32SignedFloat,
                                       .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
                    r->BindBufferIndirectRead(self, draw.dispatch);
                    r->BindTextureSampler(self, TexSampler, "textureSampler");
                    r->BindDescriptorSetRead(self, "gTextures2D", gpu.textures2D->GetDescriptorSetLayout());
                    SetRasterFlagsCommon(self, r);
                },
                [=](PassHandle self, Renderer* r, RHICommandList* cmd)
                {
                    RHIExtent2D wh{w, h};
                    if (early)
                        r->CmdBeginGraphics(self, cmd, wh,
                                            {{{RHIAttachmentLoadOp::Clear},
                                              {RHIAttachmentLoadOp::Clear},
                                              {RHIAttachmentLoadOp::Clear},
                                              {RHIAttachmentLoadOp::Clear}}},
                                            {RHIAttachmentLoadOp::Clear, {0.0f, 0}});
                    else // Don't clear depth in stage 2.
                        r->CmdBeginGraphics(self, cmd, wh,
                                            {{{RHIAttachmentLoadOp::Load},
                                              {RHIAttachmentLoadOp::Load},
                                              {RHIAttachmentLoadOp::Load},
                                              {RHIAttachmentLoadOp::Load}}},
                                            {RHIAttachmentLoadOp::Load});
                    r->CmdSetPipeline(self, cmd);
                    cmd->SetViewport(0, 0, w, h, 0, 1, true).SetScissor(0, 0, w, h);
                    r->CmdBindDescriptorSet(self, cmd, "gTextures2D", gpu.textures2D->GetDescriptorSet());
                    auto* dispatchBuffer = r->DerefResource(draw.dispatch).Get<RHIBuffer*>();
                    cmd->DrawMeshTasksIndirect(dispatchBuffer, 0, 1, sizeof(MeshletTaskDispatch));
                    cmd->EndGraphics();
                });
            if (early && cullOcclusion)
            {
                // TODO: Single pass currently present higher register pressure than expected (72 VGPRs?)
                //       Figure out where I messed up.
                if (true)
                    createCSMipGenerationSinglePass(renderer, "Early HiZ Mip Gen", RHIDeviceQueueType::Graphics,
                                                    Depth, HIZ.Current(), RHIResourceFormat::D32SignedFloat,
                                                    RHIResourceFormat::R32SignedFloat, RHITextureAspectFlagBits::Depth,
                                                    RHITextureAspectFlagBits::Color, HIZSampler, HIZMips, 1,
                                                    HIZSamplerDesc.reduction);
                else
                    createCSMipGenerationPasses(renderer, "Early HiZ Mip Gen", RHIDeviceQueueType::Graphics,
                                                Depth, HIZ.Current(),
                                                RHIResourceFormat::D32SignedFloat, RHIResourceFormat::R32SignedFloat,
                                                RHITextureAspectFlagBits::Depth, RHITextureAspectFlagBits::Color,
                                                HIZSampler, HIZMips);
            }
        };
        auto AddInstancePostPass = [=]()
        {
            renderer->CreatePass(
                "Indirect Meshlet Cull Generation [Stage 2]", RHIDeviceQueueType::Graphics, 0u,
                [=](PassHandle self, Renderer* r)
                {
                    uint32_t flags = cfg.cullFlags;
                    r->BindShader(self, RHIShaderStageBits::Compute, "post",
                                  r->GetApplication()->ResolveRelativePathBase(
                                      "Data/Shaders/ECSCullInstances.spv"),
                                  AsBytes(AsSpan(flags)));
                    r->BindBufferUniform(self, GlobalUBO, RHIPipelineStageBits::ComputeShader, "globalParams");
                    r->BindBufferStorageRead(self, InstanceBuffer, RHIPipelineStageBits::ComputeShader, "instances");
                    r->BindBufferStorageRead(self, PrimitiveBuffer, RHIPipelineStageBits::ComputeShader, "primitive");
                    r->BindBufferUnordered(self, IndirectTasks, RHIPipelineStageBits::ComputeShader, "outTasks");
                    r->BindBufferUnordered(self, IndirectTaskCounter, RHIPipelineStageBits::ComputeShader,
                                           "outTasksCounter");
                    r->BindBufferUnordered(self, IndirectTaskDispatch, RHIPipelineStageBits::ComputeShader,
                                           "outTasksDispatch");
                    r->BindBufferUnordered(self, OccludedInstanceCounter, RHIPipelineStageBits::ComputeShader,
                                           "occludedInstancesCounter");
                    r->BindBufferUnordered(self, OccludedInstances, RHIPipelineStageBits::ComputeShader,
                                           "occludedInstances");
                    r->BindBufferUnordered(self, OccludedInstanceDispatch, RHIPipelineStageBits::ComputeShader,
                                           "occludedInstancesDispatch");
                    r->BindBufferUnordered(self, Visibility, RHIPipelineStageBits::ComputeShader, "visibility");
                    r->BindBufferIndirectRead(self, OccludedInstanceDispatch);
                    r->BindTextureSampler(self, HIZSampler, "hizSampler");
                    r->BindTextureSRV(self, HIZ.Current(), "hiz", RHIPipelineStageBits::ComputeShader,
                                      RHITextureViewDesc{.format = RHIResourceFormat::R32SignedFloat,
                                                         .range = RHITextureSubresourceRange::Create(
                                                             RHITextureAspectFlagBits::Color, 0, HIZMips)});
                },
                [=](PassHandle self, Renderer* r, RHICommandList* cmd)
                {
                    r->CmdSetPipeline(self, cmd);
                    cmd->DispatchIndirect(r->DerefResource(OccludedInstanceDispatch).Get<RHIBuffer*>(), 0);
                });
        };
        if (hasMeshShaders)
        {
            AddMeshletStage(true);
            if (cullOcclusion)
            {
                AddInstancePostPass();
                AddMeshletStage(false);
            }
        }
        else
        {
            renderer->CreatePass(
                "GBuffer Clear", RHIDeviceQueueType::Graphics, 0u,
                [=](PassHandle self, Renderer* r)
                {
                    r->BindTextureRTV(self, GBufferRT0,
                                      {.format = RHIResourceFormat::R8G8B8A8Unorm,
                                       .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color)});
                    r->BindTextureRTV(self, GBufferRT1,
                                      {.format = kGBufferNormalFormat,
                                       .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color)});
                    r->BindTextureRTV(self, GBufferRT2,
                                      {.format = RHIResourceFormat::B10G11R11Ufloat,
                                       .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color)});
                    r->BindTextureRTV(self, InstanceIDBuffer,
                                      {.format = RHIResourceFormat::R32Uint,
                                       .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color)});
                    r->BindTextureDSV(self, Depth,
                                      {.format = RHIResourceFormat::D32SignedFloat,
                                       .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
                },
                [=](PassHandle self, Renderer* r, RHICommandList* cmd)
                {
                    RHIExtent2D wh{w, h};
                    r->CmdBeginGraphics(self, cmd, wh,
                                        {{{RHIAttachmentLoadOp::Clear},
                                          {RHIAttachmentLoadOp::Clear},
                                          {RHIAttachmentLoadOp::Clear},
                                          {RHIAttachmentLoadOp::Clear}}},
                                        {RHIAttachmentLoadOp::Clear, {0.0f, 0}});
                    cmd->EndGraphics();
                });
        }
        auto const colorRange = RHITextureSubresourceRange::Create();
        RHITextureViewDesc const idView{.format = RHIResourceFormat::R32Uint, .range = colorRange};
        RHITextureViewDesc const depthView{.format = RHIResourceFormat::D32SignedFloat,
                                           .range =
                                               RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)};
        auto addIndirectDraw = [=](bool curves)
        {
            auto const label = Format("GBuffer {}", curves ? "Curves" : "Meshes");
            // One command per scene instance at most, including fallback draws on devices without mesh shaders.
            constexpr uint32_t capacity = kMaxInstanceCount;
            auto commands = renderer->CreateResource(
                Format("{} Commands", label),
                RHIBufferDesc{.usage = IndirectBuffer | StorageBuffer, .size = capacity * sizeof(DrawIndirectCommand)});
            auto count = renderer->CreateResource(
                Format("{} Count", label),
                RHIBufferDesc{.usage = IndirectBuffer | StorageBuffer | TransferDestination, .size = sizeof(uint32_t)});
            auto ids =
                renderer->CreateResource(Format("{} Instances", label),
                                         RHIBufferDesc{.usage = StorageBuffer, .size = capacity * sizeof(uint32_t)});
            renderer->CreatePass(
                Format("{} Clear", label), RHIDeviceQueueType::Graphics, 0u, [=](PassHandle p, Renderer* r)
                { r->BindBufferCopyDst(p, count); }, [=](PassHandle, Renderer* r, RHICommandList* cmd)
                { cmd->FillBuffer(r->DerefResource(count).Get<RHIBuffer*>(), 0u); });
            renderer->CreatePass(
                Format("{} Draw Gen", label), RHIDeviceQueueType::Graphics, 0u,
                [=](PassHandle p, Renderer* r)
                {
                    auto stage = RHIPipelineStageBits::ComputeShader;
                    r->BindShader(p, RHIShaderStageBits::Compute, "main",
                                  r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSIndirectDraw.spv"));
                    r->BindBufferUniform(p, GlobalUBO, stage, "globalParams");
                    r->BindBufferStorageRead(p, InstanceBuffer, stage, "instances");
                    r->BindBufferStorageRead(p, PrimitiveBuffer, stage, "primitive");
                    r->BindBufferStorageRead(p, DynamicPrimitiveBuffer, stage, "dynamicPrimitives");
                    r->BindBufferUnordered(p, commands, stage, "outDrawCmds");
                    r->BindBufferUnordered(p, ids, stage, "outDrawInstanceIDs");
                    r->BindBufferUnordered(p, count, stage, "outDrawCount");
                    r->BindPushConstant(p, RHIShaderStageBits::Compute, 0, 2 * sizeof(uint32_t));
                },
                [=](PassHandle p, Renderer* r, RHICommandList* cmd)
                {
                    CHECK_MSG(globals->instances.count <= capacity, "Indirect draw capacity exceeded");
                    uint32_t filter[2]{curves, !hasMeshShaders};
                    r->CmdSetPipeline(p, cmd);
                    r->CmdSetPushConstant(p, cmd, RHIShaderStageBits::Compute, 0, filter);
                    if (globals->instances.count)
                        r->CmdDispatch(p, cmd, {globals->instances.count, 1, 1});
                });
            renderer->CreatePass(
                label, RHIDeviceQueueType::Graphics, 0u,
                [=](PassHandle p, Renderer* r)
                {
                    auto stage = RHIPipelineStageBits::AllGraphics;
                    auto shader = [&](const char* path) { return r->GetApplication()->ResolveRelativePathBase(path); };
                    r->BindShader(
                        p, RHIShaderStageBits::Vertex, "main",
                        shader(curves ? "Data/Shaders/EVSCurveDraw.spv" : "Data/Shaders/EVSIndirectDraw.spv"));
                    r->BindShader(p, RHIShaderStageBits::Fragment, "main",
                                  shader("Data/Shaders/EPSGBuffer.spv"),
                                  AsBytes(AsSpan(gbufferFlags)));
                    r->BindBufferUniform(p, GlobalUBO, stage, "globalParams");
                    r->BindBufferStorageRead(p, InstanceBuffer, stage, "instances");
                    r->BindBufferStorageRead(p, PrimitiveBuffer, stage, "primitive");
                    r->BindBufferStorageRead(p, DynamicPrimitiveBuffer, stage, "dynamicPrimitives");
                    r->BindBufferStorageRead(p, ids, stage, "drawInstanceIDs");
                    r->BindBufferStorageRead(p, MaterialBuffer, stage, "materials");
                    r->BindBufferIndirectRead(p, commands);
                    r->BindBufferIndirectRead(p, count);
                    r->BindTextureSampler(p, TexSampler, "textureSampler");
                    r->BindDescriptorSetRead(p, "gTextures2D", gpu.textures2D->GetDescriptorSetLayout());
                    r->BindTextureRTV(p, GBufferRT0,
                                      {.format = RHIResourceFormat::R8G8B8A8Unorm, .range = colorRange});
                    r->BindTextureRTV(p, GBufferRT1,
                                      {.format = kGBufferNormalFormat, .range = colorRange});
                    r->BindTextureRTV(p, GBufferRT2,
                                      {.format = RHIResourceFormat::B10G11R11Ufloat, .range = colorRange});
                    r->BindTextureRTV(p, InstanceIDBuffer, idView);
                    r->BindTextureUAV(p, OverdrawBuffer, "overdraw", RHIPipelineStageBits::FragmentShader, idView);
                    r->BindTextureDSV(p, Depth, depthView);
                    if (curves)
                        r->PassSetRasterizerFlags(
                            p, {.cullMode = RHIPipelineState::PipelineStateDesc::Rasterizer::CullNone}, {});
                    else
                        SetRasterFlagsCommon(p, r);
                },
                [=](PassHandle p, Renderer* r, RHICommandList* cmd)
                {
                    RHIColorAttachmentLoad loads[4]{{RHIAttachmentLoadOp::Load},
                                                    {RHIAttachmentLoadOp::Load},
                                                    {RHIAttachmentLoadOp::Load},
                                                    {RHIAttachmentLoadOp::Load}};
                    r->CmdBeginGraphics(p, cmd, {w, h}, loads, {RHIAttachmentLoadOp::Load});
                    r->CmdSetPipeline(p, cmd);
                    cmd->SetViewport(0, 0, w, h, 0, 1, true).SetScissor(0, 0, w, h);
                    r->CmdBindDescriptorSet(p, cmd, "gTextures2D", gpu.textures2D->GetDescriptorSet());
                    cmd->DrawIndirectCount(r->DerefResource(commands).Get<RHIBuffer*>(), 0,
                                           r->DerefResource(count).Get<RHIBuffer*>(), 0, capacity,
                                           sizeof(DrawIndirectCommand));
                    cmd->EndGraphics();
                });
        };
        if (gpu.hasDynamicGeometry || !hasMeshShaders)
            addIndirectDraw(false);
        if (gpu.hasCurveGeometry)
            addIndirectDraw(true);
        if (cullOcclusion)
            createCSMipGenerationSinglePass(renderer, "Final HiZ Mip Gen", RHIDeviceQueueType::Graphics,
                                            Depth, HIZ.Current(), RHIResourceFormat::D32SignedFloat,
                                            RHIResourceFormat::R32SignedFloat,
                                            RHITextureAspectFlagBits::Depth, RHITextureAspectFlagBits::Color,
                                            HIZSampler, HIZMips, 1, HIZSamplerDesc.reduction);
        if (cfg.viewFlags & ViewFlagsBits::Overdraw)
        {
            renderer->CreatePass(
                "Overdraw CS Reduce", RHIDeviceQueueType::Compute, 0u,
                [=](PassHandle self, Renderer* r)
                {
                    r->BindShader(self, RHIShaderStageBits::Compute, "main",
                                  r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSOverdrawReduce.spv"));
                    r->BindTextureSRV(self, OverdrawBuffer, "texture", RHIPipelineStageBits::ComputeShader,
                                      RHITextureViewDesc{.format = RHIResourceFormat::R32Uint,
                                                         .range = RHITextureSubresourceRange::Create()});
                    r->BindBufferUnordered(self, ReduceBuffer, RHIPipelineStageBits::ComputeShader, "globalMax");
                    r->BindPushConstant(self, RHIShaderStageBits::Compute, 0, sizeof(RHIExtent2D));
                },
                [=](PassHandle self, Renderer* r, RHICommandList* cmd)
                {
                    RHIExtent2D wh{w, h};
                    r->CmdSetPipeline(self, cmd);
                    r->CmdSetPushConstant(self, cmd, RHIShaderStageBits::Compute, 0, wh);
                    r->CmdDispatch(self, cmd, {wh.x, wh.y, 1});
                });
        }
        out.extent = {w, h};
        out.globalUBO = GlobalUBO;
        out.depth = Depth;
        out.baseColorRoughness = GBufferRT0;
        out.normalMetallic = GBufferRT1;
        out.instanceID = InstanceIDBuffer;
        if (cfg.probeDebug >= 7) // The Editor supplies a separate bake diagnostic pass over the G-buffer.
            return;
        ResourceHandle DebugOutput = kInvalidHandle;
        // Debug views
        if (cfg.viewFlags & ViewFlagsBits::Overdraw)
        {
            DebugOutput = renderer->CreateResource("Overdraw Debug Output",
                                                   RHITextureDesc{.usage = RHITextureUsageBits::RenderTarget |
                                                                      RHITextureUsageBits::SampledImage |
                                                                      RHITextureUsageBits::TransferSource,
                                                                  .extent = {w, h, 1},
                                                                  .format = RHIResourceFormat::R8G8B8A8Unorm});
            createPSFullscreenPassRTV(
                renderer, "Overdraw Debug", DebugOutput,
                RHITextureViewDesc{.format = RHIResourceFormat::R8G8B8A8Unorm,
                                   .range = RHITextureSubresourceRange::Create()},
                {w, h},
                [=](PassHandle self, Renderer* r)
                {
                    r->BindShader(self, RHIShaderStageBits::Fragment, "fragMain",
                                  r->GetApplication()->ResolveRelativePathBase("Data/Shaders/EPSOverdrawDebug.spv"));
                    r->BindTextureSRV(self, OverdrawBuffer, "overdraw", RHIPipelineStageBits::FragmentShader,
                                      RHITextureViewDesc{.format = RHIResourceFormat::R32Uint,
                                                         .range = RHITextureSubresourceRange::Create()});
                    r->BindBufferStorageRead(self, ReduceBuffer, RHIPipelineStageBits::FragmentShader, "globalMax");
                },
                [](PassHandle, Renderer*, RHICommandList*) {});
        }
        else
        {
            const auto aovFormat = out.aovFormat;
            // Before-lighting extensions can bind the writable diffuse target.
            // With probes, the RT base also writes diffuse GI. Only an emissive-only base can alias RT2.
            const bool probeLighting = gpu.probeVolumeBuffer != kInvalidHandle && !disableRT;
            const bool useEmissive = useRTShadows && !probeLighting && !lightmapped && std::ranges::none_of(features, [](RasterFeature const& f)
            {
                return f.injectionPoint != RasterInjectionPoint::AfterLighting && f.callback &&
                       f.callback != GTAOFeatureCallback && f.SupportsRenderer(RendererKind::Raster);
            });
            auto DiffuseBuffer = useEmissive ? GBufferRT2 : renderer->CreateResource(
                "Diffuse",
                RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage |
                                   RHITextureUsageBits::TransferSource | RHITextureUsageBits::RenderTarget,
                               .extent = {w, h, 1},
                               .format = aovFormat});
            auto SpecularBuffer = renderer->CreateResource(
                "Specular",
                RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage |
                                   RHITextureUsageBits::TransferSource | RHITextureUsageBits::RenderTarget,
                               .extent = {w, h, 1},
                               .format = aovFormat});
            bool const useRelax = FOUNDATION_WITH_NRD && cfg.rasterDenoise && (useRTShadows || useScreenIndirect || useScreenReflections);
            const bool screenLighting = useScreenIndirect || useScreenReflections || useRTShadows;
            // With RT direct lighting, base specular contains only the environment term.
            ResourceHandle environmentSpecular = SpecularBuffer;
            const bool separateEnvironment = useScreenReflections && !useRTShadows;
            if (separateEnvironment)
                environmentSpecular = renderer->CreateResource(
                    "Raster Environment Specular",
                    RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                                   .extent = {w, h, 1}, .format = aovFormat});
            using Address = RHIDeviceSampler::SamplerDesc::AddressMode;
            auto reflectionSampler =
                renderer->CreateSampler({.addressMode = {Address::ClampToEdge, Address::ClampToEdge, Address::ClampToEdge}});
            auto LUTSampler = renderer->CreateSampler({.addressMode = {
                                                           .u = RHIDeviceSampler::SamplerDesc::AddressMode::ClampToEdge,
                                                           .v = RHIDeviceSampler::SamplerDesc::AddressMode::ClampToEdge,
                                                           .w = RHIDeviceSampler::SamplerDesc::AddressMode::ClampToEdge,
                                                       }});
            RasterFeatureContext effectCtx{
                .renderer = renderer,
                .globals = globals,
                .gpu = gpu.scene,
                .cfg = &cfg,
                .extent = {w, h},
                .globalUBO = GlobalUBO,
                .primitiveBuffer = PrimitiveBuffer,
                .dynamicPrimitiveBuffer = DynamicPrimitiveBuffer,
                .instanceBuffer = InstanceBuffer,
                .materialBuffer = MaterialBuffer,
                .lightBuffer = LightBuffer,
                .reflectionProbeBuffer = gpu.reflectionProbeBuffer,
                .tlas = TLAS,
                .gbuffer0 = GBufferRT0,
                .gbuffer1 = GBufferRT1,
                .gbuffer2 = GBufferRT2,
                .depth = Depth,
                .instanceID = InstanceIDBuffer,
                .hiz = HIZ,
                .hizSampler = HIZSampler,
                .diffuse = DiffuseBuffer,
                .specular = SpecularBuffer,
                .aovFormat = aovFormat,
            };
            // Probe sky visibility also feeds the base specular pass when RT direct is active.
            bool exactProbes = gpu.probeVolumeBuffer != kInvalidHandle && cfg.probeExactVisibility && hasInlineRT;
            if (useRTShadows || exactProbes)
                BuildGPUSceneAccelerationStructureUpdatePass(renderer, gpu);
            RasterDirectSamples direct;
            if (useRTShadows)
            {
                if (cfg.rasterLocalLightPeriod)
                    BuildGPUSceneLightBVHRefitPasses(renderer, gpu, GlobalUBO);
                direct = BuildRasterDirect(effectCtx, gpu, LUTSampler);
                out.directDiffuse = direct.diffuse;
                out.directSpecular = direct.specular;
            }
            bool const useGTAO = std::any_of(features.begin(), features.end(), [](RasterFeature const& feature)
            {
                return feature.callback == GTAOFeatureCallback && feature.SupportsRenderer(RendererKind::Raster);
            });
            if (useGTAO || screenLighting)
                effectCtx.screenHiZ = BuildScreenHiZ(renderer, {w, h}, Depth, GlobalUBO,
                                                      useScreenIndirect || useScreenReflections, direct.trace);
            BuildRenderFeatures(effectCtx, RasterInjectionPoint::AfterGBuffer, features);
            BuildRenderFeatures(effectCtx, RasterInjectionPoint::BeforeLighting, features);
            bool hasAmbientOcclusion = effectCtx.ambientOcclusion != kInvalidHandle;
            if (!hasAmbientOcclusion && gpu.probeVolumeBuffer == kInvalidHandle)
            {
                effectCtx.ambientOcclusion = renderer->CreateResource(
                    "Ambient Occlusion Neutral",
                    RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                                   .extent = {w, h, 1},
                                   .format = RHIResourceFormat::R16Unorm});
                auto NeutralAO = effectCtx.ambientOcclusion;
                renderer->CreatePass(
                    "Ambient Occlusion Neutral Clear", RHIDeviceQueueType::Graphics, 0u,
                    [=](PassHandle self, Renderer* r)
                    {
                        r->BindTextureUAV(self, NeutralAO, "texture", RHIPipelineStageBits::ComputeShader,
                                          RHITextureViewDesc{.format = effectCtx.ambientFormat,
                                                             .range = RHITextureSubresourceRange::Create()});
                        r->BindShader(self, RHIShaderStageBits::Compute, "main",
                                      r->GetApplication()->ResolveRelativePathBase("Data/Shaders/CSClearBuffer.spv"));
                        r->BindPushConstant(self, RHIShaderStageBits::Compute, 0, sizeof(CSClearBufferData));
                    },
                    [=](PassHandle self, Renderer* r, RHICommandList* cmd)
                    {
                        CSClearBufferData cdata{float4(1.0f), w, h};
                        r->CmdSetPipeline(self, cmd);
                        r->CmdSetPushConstant(self, cmd, RHIShaderStageBits::Compute, 0, cdata);
                        r->CmdDispatch(self, cmd, {cdata.w, cdata.h, 1});
                    });
            }
            if (gpu.probeVolumeBuffer != kInvalidHandle && cfg.probeDebug)
            {
                out.debugOutput = BuildProbeDebug(effectCtx, gpu, exactProbes);
                return;
            }
            const uint32_t giLayers = probeLighting ? uint32_t(useScreenIndirect) + uint32_t(useScreenReflections) : 0;
            if (giLayers)
                effectCtx.probeGI = renderer->CreateResource("Screen probe GI",
                    RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                                   .extent = {w, h, 1}, .format = RHIResourceFormat::R32Uint, .arrayLayers = giLayers});
            renderer->CreatePass(
                "Lighting", RHIDeviceQueueType::Graphics, 0u,
                [=](PassHandle self, Renderer* r)
                {
                    uint32_t lightingFlags = lightingViewFlags |
                        (hasAmbientOcclusion ? to_integer(ViewFlagsBits::EnableRasterAmbientOcclusion) : 0u);
                    String shader;
                    if (probeLighting)
                    {
                        shader = Format("Data/Shaders/ECSLighting_Probes{}{}{}.spv", giLayers ? "GI" : "",
                                        separateEnvironment ? "Reflections" : "", exactProbes ? "Exact" : "");
                        lightingFlags = BindProbeAO(effectCtx, self, r) |
                            (normalizeReflections ? kProbeNormalize : 0u) |
                            (cfg.probeSpecularOcclusion ? kProbeSkyOcclusion : 0u) |
                            (useRTShadows ? kProbeDeferredDirect : 0u) |
                            (useScreenIndirect ? kProbeScreenDiffuse : 0u) |
                            (useScreenReflections ? kProbeScreenSpecular : 0u);
                        BindProbeField(r, self, gpu, LUTSampler, exactProbes);
                        if (giLayers)
                            r->BindTextureUAV(self, effectCtx.probeGI, "probeGI", RHIPipelineStageBits::ComputeShader,
                                              ProbeGIView(giLayers));
                    }
                    else if (useRTShadows && !lightmapped)
                        shader = useEmissive ? "Data/Shaders/ECSLighting_Specular.spv" :
                                               "Data/Shaders/ECSLighting_Base.spv";
                    else
                    {
                        shader = separateEnvironment ? "Data/Shaders/ECSLighting_Reflections.spv" :
                                                        "Data/Shaders/ECSLighting.spv";
                        r->BindBufferStorageRead(self, InstanceBuffer, RHIPipelineStageBits::ComputeShader, "instances");
                        r->BindTextureSRV(self, InstanceIDBuffer, "instanceID", RHIPipelineStageBits::ComputeShader, idView);
                        // Debug views bypass lighting even when the scene contains APV.
                        bool useAO = effectCtx.ambientOcclusion != kInvalidHandle;
                        r->BindTextureSRV(self, useAO ? effectCtx.ambientOcclusion : GBufferRT0,
                                          "ambientOcclusion", RHIPipelineStageBits::ComputeShader,
                                          {.format = useAO ? effectCtx.ambientFormat : RHIResourceFormat::R8G8B8A8Unorm,
                                           .range = RHITextureSubresourceRange::Create()});
                    }
                    r->BindShader(self, RHIShaderStageBits::Compute, "main",
                                  r->GetApplication()->ResolveRelativePathBase(shader), AsBytes(AsSpan(lightingFlags)));
                    if (separateEnvironment)
                        r->BindTextureUAV(self, environmentSpecular, "environmentSpecularOutput",
                                          RHIPipelineStageBits::ComputeShader,
                                          {.format = aovFormat,
                                           .range = RHITextureSubresourceRange::Create()});
                    r->BindBufferUniform(self, GlobalUBO, RHIPipelineStageBits::ComputeShader, "globalParams");
                    r->BindTextureSRV(self, GBufferRT0, "RT0", RHIPipelineStageBits::ComputeShader,
                                      RHITextureViewDesc{.format = RHIResourceFormat::R8G8B8A8Unorm,
                                                         .range = RHITextureSubresourceRange::Create()});
                    r->BindTextureSRV(self, GBufferRT1, "RT1", RHIPipelineStageBits::ComputeShader,
                                      RHITextureViewDesc{.format = kGBufferNormalFormat,
                                                         .range = RHITextureSubresourceRange::Create()});
                    if (!useEmissive)
                        r->BindTextureSRV(self, GBufferRT2, "RT2", RHIPipelineStageBits::ComputeShader,
                                          {.format = RHIResourceFormat::B10G11R11Ufloat,
                                           .range = RHITextureSubresourceRange::Create()});
                    r->BindTextureSRV(self, Depth, "depth", RHIPipelineStageBits::ComputeShader,
                                      RHITextureViewDesc{.format = RHIResourceFormat::D32SignedFloat,
                                                         .range = RHITextureSubresourceRange::Create(
                                                             RHITextureAspectFlagBits::Depth)});
                    r->BindBufferStorageRead(self, LightBuffer, RHIPipelineStageBits::ComputeShader, "lights");
                    r->BindTextureSampler(self, LUTSampler, "gLutSampler");
                    r->BindTextureSampler(self, reflectionSampler, "reflectionSampler");
                    r->BindBufferStorageRead(self, effectCtx.reflectionProbeBuffer, RHIPipelineStageBits::ComputeShader,
                                             "reflectionProbes");
                    r->BindDescriptorSetRead(self, "gTextures2D", gpu.textures2D->GetDescriptorSetLayout());
                    r->BindDescriptorSetRead(self, "gTexturesCube", gpu.texturesCube->GetDescriptorSetLayout());
                    if (!useEmissive)
                        r->BindTextureUAV(self, DiffuseBuffer, "diffuseOutput", RHIPipelineStageBits::ComputeShader,
                                          {.format = aovFormat,
                                           .range = RHITextureSubresourceRange::Create()});
                    r->BindTextureUAV(self, SpecularBuffer, "specularOutput", RHIPipelineStageBits::ComputeShader,
                                      RHITextureViewDesc{.format = aovFormat,
                                                         .range = RHITextureSubresourceRange::Create()});
                },
                [=](PassHandle self, Renderer* r, RHICommandList* cmd)
                {
                    if (probeLighting)
                        CmdSetProbePipeline(r, self, cmd, gpu);
                    else
                        r->CmdSetPipeline(self, cmd);
                    r->CmdBindDescriptorSet(self, cmd, "gTextures2D", gpu.textures2D->GetDescriptorSet());
                    r->CmdBindDescriptorSet(self, cmd, "gTexturesCube", gpu.texturesCube->GetDescriptorSet());
                    r->CmdDispatch(self, cmd, {w, h, 1});
                });
            if (useRelax)
                out.motionVectors = BuildGeometryMotionVectors(renderer, gpu, out);
            const bool fog = !disableRT && gpu.volumeBuffer != kInvalidHandle;
            if (screenLighting)
            {
                // Fog and AfterLighting extensions may modify the AOVs, including in place.
                const bool combine = sceneColor && !fog && !forward &&
                    std::ranges::none_of(features,
                                         [](RasterFeature const& f)
                                         {
                                             return f.injectionPoint == RasterInjectionPoint::AfterLighting &&
                                                 f.callback && f.SupportsRenderer(RendererKind::Raster);
                                         });
                BuildRasterScreenLighting(effectCtx, environmentSpecular, direct, useScreenIndirect, useScreenReflections,
                                          useRelax ? out.motionVectors : kInvalidHandle, LUTSampler,
                                          combine ? sceneColor : nullptr);
            }
            if (fog || forward)
            {
                out.diffuse = effectCtx.diffuse;
                out.specular = effectCtx.specular;
                Froxel::Field field{};
                if (fog)
                    BuildFogVolumePass(renderer, gpu, cfg, useRTShadows, out, forward ? &field : nullptr);
                if (forward)
                    BuildTransparency(renderer, globals, gpu, cfg, useRTShadows, field, out);
                effectCtx.diffuse = out.diffuse;
                effectCtx.specular = out.specular;
            }
            BuildRenderFeatures(effectCtx, RasterInjectionPoint::AfterLighting, features);
            out.diffuse = effectCtx.diffuse;
            out.specular = effectCtx.specular;
        }
        out.debugOutput = DebugOutput;
    }
}
