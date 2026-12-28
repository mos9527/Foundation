#include "Rasterizer.hpp"
#include <RenderUtils/CSClearBuffer.hpp>
#include <RenderUtils/CSMipGeneration.hpp>
#include <RenderUtils/PSFullscreen.hpp>
#include <algorithm>
#include <bit>
#include "FogVolume.hpp"
#include "GPUScene.hpp"
#include "Rasterizer/DrawQueue.hpp"
#include "Rasterizer/GTAO.hpp"
#include "Rasterizer/ProbeLighting.hpp"
#include "Rasterizer/RTScreenLighting.hpp"
#include "Rasterizer/TAA.hpp"
#include "Rasterizer/Transparency.hpp"
#include "Shaders/RasterParams.h"
using namespace Foundation;
using namespace RenderUtils;

const ViewFlags kDisableRTBuildFlags = ViewFlagsBits::Overdraw | ViewFlagsBits::Meshlet | ViewFlagsBits::BaseColor |
    ViewFlagsBits::Normal | ViewFlagsBits::Position | ViewFlagsBits::LightTiles | ViewFlagsBits::TextureLOD |
    ViewFlagsBits::LightmapUnlit | ViewFlagsBits::LightmapLightingOnly | ViewFlagsBits::VisibilityBuffer;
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
    const bool inspectVisibility = cfg.viewFlags & ViewFlagsBits::VisibilityBuffer;
    // Inspect the real opaque/masked winners unless a diagnostic explicitly requests another queue.
    const uint32_t debugQueues = inspectVisibility && !cfg.rasterDebugQueues
        ? RasterQueueBit(RasterQueue::Opaque) : cfg.rasterDebugQueues;
    bool const disableRT =
        (cfg.viewFlags & kDisableRTBuildFlags) || (cfg.probeDebug && gpu.probeVolumeBuffer != kInvalidHandle);
    uint32_t queues = gpu.scene->GetRasterQueueMask();
    if (cfg.oitCapture && !(queues & RasterQueueBit(RasterQueue::Transmission)))
        queues |= RasterQueueBit(RasterQueue::Transparency);
    if (disableRT || debugQueues || (cfg.froxel.display && gpu.volumeBuffer != kInvalidHandle))
        queues = RasterQueueBit(RasterQueue::Opaque);
    bool const layered = (queues & ~RasterQueueBit(RasterQueue::Opaque)) != 0;
    CHECK_MSG(renderer->GetDevice()->GetCapabilities().meshShaders,
              "Rasterizer requires mesh shaders and fragment primitive IDs");
    bool const temporalCoverage = cfg.temporalReconstruction || std::any_of(features.begin(), features.end(), [](RasterFeature const& feature)
    {
        return feature.callback == TAAFeatureCallback && feature.SupportsRenderer(RendererKind::Raster);
    });
    out = {};
    // FSR's external surfaces require FP16, and world positions can be negative.
    const bool packedStorage = renderer->GetDevice()->GetCapabilities().packedHDRStorage;
    const bool packedHDR = packedStorage && !cfg.temporalReconstruction && !(cfg.viewFlags & ViewFlagsBits::Position);
    if (packedHDR)
        out.aovFormat = RHIResourceFormat::B10G11R11Ufloat;
    if (sceneColor)
        *sceneColor = kInvalidHandle;
    RHIExtent2D renderExtent = cfg.renderExtent;
    if (renderExtent.x == 0u || renderExtent.y == 0u)
        renderExtent = renderer->GetSwapchainExtent();
    renderExtent = glm::max(renderExtent, RHIExtent2D(16u));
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
    const auto opaque = RasterCullWork::Create(renderer, "Opaque");
    const auto earlyDraw = RasterDrawQueue::Create(renderer, RasterQueue::Opaque, "Opaque early");
    const auto lateDraw = cullOcclusion
        ? RasterDrawQueue::Create(renderer, RasterQueue::Opaque, "Opaque late", earlyDraw.indices)
        : RasterDrawQueue{};
    ResourceHandle OccludedInstances = kInvalidHandle;
    ResourceHandle OccludedInstanceCounter = kInvalidHandle;
    ResourceHandle OccludedInstanceDispatch = kInvalidHandle;
    {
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
        opaque.counter, opaque.dispatch, OccludedInstanceCounter, OccludedInstanceDispatch,
        earlyDraw.counter, earlyDraw.dispatch, lateDraw.counter, lateDraw.dispatch};
    uint32_t const gbufferFlags = cfg.viewFlags |
        (cfg.forceTextureLOD0 ? ViewFlagsBits::ForceTextureLOD0 : ViewFlagsBits{});
    // Keep lighting and reconstruction options out of the visibility and surface PSOs.
    constexpr auto materialBits = ViewFlagsBits::Meshlet | ViewFlagsBits::ForceTextureLOD0;
    uint32_t const resolveFlags = gbufferFlags & to_integer(materialBits | ViewFlagsBits::TextureLOD |
        ViewFlagsBits::RasterLightmap | ViewFlagsBits::LightmapUnlit | ViewFlagsBits::LightmapLightingOnly);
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
            view.dbgViewFlags = gbufferFlags;
            if (gpu.probeVolumeBuffer == kInvalidHandle)
                view.probeVolumes = {};
            view.reflectionNormalization = normalizeReflections;
            view.rasterCoverageFrame = temporalCoverage ? view.frameNumber : 0u;
            view.rasterPackedHDR = packedHDR;
            view.rasterQueueMask = queues;
            view.rasterDebugQueues = debugQueues;
            view.rasterFaceCulling = (cfg.cullFlags & CullFlagsBits::Backface) ? 1u : 0u;
            if (gpu.volumeBuffer != kInvalidHandle)
                CullFogVolumes(view, *gpu.scene, cfg.froxel.enabled || layered ? cfg.froxel.range : 0.f,
                               cfg.froxel.startDistance);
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
    /* Meshlet Drawing */
    uint32_t w = renderExtent.x, h = renderExtent.y;
    auto Depth = renderer->CreateResource(
        "Depth",
        RHITextureDesc{.usage = RHITextureUsageBits::DepthStencil | RHITextureUsageBits::SampledImage |
                           RHITextureUsageBits::TransferSource,
                       .extent = {w, h, 1},
                       .format = RHIResourceFormat::D32SignedFloat});
    // Beyond 4096 source pixels CSHiZ widens the first reduction to fit SPD's twelve levels.
    const uint32_t HIZWidth = cullOcclusion ? std::min(std::bit_ceil(w) / 2, 2048u) : 1u;
    const uint32_t HIZHeight = cullOcclusion ? std::min(std::bit_ceil(h) / 2, 2048u) : 1u;
    const uint32_t HIZMips = std::bit_width(std::max(HIZWidth, HIZHeight));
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
    auto buildHiZ = [=](StringView label)
    {
        createCSMipGenerationSinglePass(renderer, label, RHIDeviceQueueType::Graphics, Depth, HIZ.Current(),
                                        RHIResourceFormat::D32SignedFloat, RHIResourceFormat::R32SignedFloat,
                                        RHITextureAspectFlagBits::Depth, RHITextureAspectFlagBits::Color,
                                        HIZSampler, HIZMips, 1, HIZSamplerDesc.reduction, true);
    };
    Froxel::DepthPyramid const previousHiZ{HIZ.Previous(), HIZSampler, HIZMips};
    Froxel::DepthPyramid const currentHiZ{HIZ.Current(), HIZSampler, HIZMips};
    {
        renderer->CreatePass(
            "Indirect Meshlet Cull Generation", RHIDeviceQueueType::Graphics, 0u,
            [=](PassHandle self, Renderer* r)
            {
                opaque.BindInstances(r, self, gpu, GlobalUBO, cfg.cullFlags, previousHiZ, RasterQueue::Opaque);
                r->BindBufferUnordered(self, OccludedInstanceCounter, RHIPipelineStageBits::ComputeShader,
                                       "occludedInstancesCounter");
                r->BindBufferUnordered(self, OccludedInstances, RHIPipelineStageBits::ComputeShader,
                                       "occludedInstances");
                r->BindBufferUnordered(self, OccludedInstanceDispatch, RHIPipelineStageBits::ComputeShader,
                                       "occludedInstancesDispatch");
            },
            [=](PassHandle self, Renderer* r, RHICommandList* cmd)
            {
                CHECK_MSG(globals->instances.count <= kMaxInstanceCount,
                          "Raster instance culling supports at most {} instances", kMaxInstanceCount);
                r->CmdSetPipeline(self, cmd);
                r->CmdDispatch(self, cmd, {globals->instances.count, 1, 1});
            });
    }
    const RHITextureViewDesc idView{.format = RHIResourceFormat::R32Uint, .range = RHITextureSubresourceRange::Create()};
    auto visibility = renderer->CreateResource("Visibility",
        RHITextureDesc{.usage = RHITextureUsageBits::RenderTarget | RHITextureUsageBits::SampledImage,
                       .extent = {w, h, 1}, .format = RHIResourceFormat::R32Uint});
    const bool overdraw = cfg.viewFlags & ViewFlagsBits::Overdraw;
    auto OverdrawBuffer = renderer->CreateResource("Overdraw Buffer",
        RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                       .extent = {overdraw ? w : 1u, overdraw ? h : 1u, 1}, .format = RHIResourceFormat::R32Uint});
    auto surface = [=](const char* name, RHIResourceFormat format)
    {
        return renderer->CreateResource(name,
            RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::TransferSource |
                                   RHITextureUsageBits::SampledImage,
                           .extent = {w, h, 1}, .format = format});
    };
    const auto emissionFormat = packedStorage ? RHIResourceFormat::B10G11R11Ufloat :
                                               RHIResourceFormat::R16G16B16A16SignedFloat;
    auto GBufferRT0 = surface(inspectVisibility ? "Visibility debug output" : "GBuffer 0", RHIResourceFormat::R8G8B8A8Unorm);
    auto GBufferRT1 = inspectVisibility ? kInvalidHandle : surface("GBuffer 1", kGBufferNormalFormat);
    auto GBufferRT2 = inspectVisibility ? kInvalidHandle : surface("GBuffer 2", emissionFormat);
    auto InstanceIDBuffer = surface("Instance ID Buffer", RHIResourceFormat::R32Uint);
    auto ReduceBuffer = renderer->CreateResource(
        "Reduced Values", RHIBufferDesc{.usage = StorageBuffer | TransferDestination, .size = sizeof(uint32_t) * 256});
    if (overdraw)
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
        auto AddMeshletStage = [=](bool early)
        {
            const auto draw = early ? earlyDraw : lateDraw;
            uint32_t flags = cfg.cullFlags | (early ? CullFlagsBits::StageEarly : CullFlagsBits::StageLate);
            opaque.CullMeshlets(renderer, early ? "Indirect Meshlet Cull Dispatch [Stage 1]" :
                                                  "Indirect Meshlet Cull Dispatch [Stage 2]",
                                 gpu, GlobalUBO, flags, early ? previousHiZ : currentHiZ, draw);
            for (bool masked : {false, true})
            {
                auto label = Format("Visibility {} [Stage {}]", masked ? "masked" : "solid", early ? 1 : 2);
                renderer->CreatePass(
                    label, RHIDeviceQueueType::Graphics, 0u,
                    [=](PassHandle p, Renderer* r)
                    {
                        draw.Bind(r, p, gpu, GlobalUBO, opaque.tasks, masked);
                        auto shader = masked ? "Data/Shaders/EPSVisibility_Masked.spv" : "Data/Shaders/EPSVisibility.spv";
                        uint32_t const coverageFlags = gbufferFlags & to_integer(ViewFlagsBits::Overdraw |
                            (masked ? materialBits : ViewFlagsBits{}));
                        r->BindShader(p, RHIShaderStageBits::Fragment, "main",
                                      r->GetApplication()->ResolveRelativePathBase(shader), AsBytes(AsSpan(coverageFlags)));
                        r->BindTextureRTV(p, visibility, idView);
                        r->BindTextureUAV(p, OverdrawBuffer, "overdraw", RHIPipelineStageBits::FragmentShader, idView);
                        r->BindTextureDSV(p, Depth,
                            {.format = RHIResourceFormat::D32SignedFloat,
                             .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
                        if (masked)
                        {
                            r->BindTextureSampler(p, TexSampler, "textureSampler");
                            r->BindDescriptorSetRead(p, "gTextures2D", gpu.textures2D->GetDescriptorSetLayout());
                        }
                        r->PassSetRasterizerFlags(
                            p, {.cullMode = RHIPipelineState::PipelineStateDesc::Rasterizer::CullNone}, {});
                    },
                    [=](PassHandle p, Renderer* r, RHICommandList* cmd)
                    {
                        auto op = early && !masked ? RHIAttachmentLoadOp::Clear : RHIAttachmentLoadOp::Load;
                        r->CmdBeginGraphics(p, cmd, {w, h}, {{{op}}}, {op, {0.f, 0}});
                        r->CmdSetPipeline(p, cmd);
                        cmd->SetViewport(0, 0, w, h, 0, 1, true).SetScissor(0, 0, w, h);
                        if (masked)
                            r->CmdBindDescriptorSet(p, cmd, "gTextures2D", gpu.textures2D->GetDescriptorSet());
                        draw.Draw(r, cmd, masked);
                        cmd->EndGraphics();
                    });
            }
            if (early && cullOcclusion)
                buildHiZ("Early HiZ Mip Gen");
        };
        auto AddInstancePostPass = [=]()
        {
            renderer->CreatePass(
                "Indirect Meshlet Cull Generation [Stage 2]", RHIDeviceQueueType::Graphics, 0u,
                [=](PassHandle self, Renderer* r)
                {
                    opaque.BindInstances(r, self, gpu, GlobalUBO, cfg.cullFlags, currentHiZ, RasterQueue::Opaque, true);
                    r->BindBufferUnordered(self, OccludedInstanceCounter, RHIPipelineStageBits::ComputeShader,
                                           "occludedInstancesCounter");
                    r->BindBufferUnordered(self, OccludedInstances, RHIPipelineStageBits::ComputeShader,
                                           "occludedInstances");
                    r->BindBufferUnordered(self, OccludedInstanceDispatch, RHIPipelineStageBits::ComputeShader,
                                           "occludedInstancesDispatch");
                    r->BindBufferIndirectRead(self, OccludedInstanceDispatch);
                },
                [=](PassHandle self, Renderer* r, RHICommandList* cmd)
                {
                    r->CmdSetPipeline(self, cmd);
                    cmd->DispatchIndirect(r->DerefResource(OccludedInstanceDispatch).Get<RHIBuffer*>(), 0);
                });
        };
        AddMeshletStage(true);
        if (cullOcclusion)
        {
            AddInstancePostPass();
            AddMeshletStage(false);
            buildHiZ("Final HiZ Mip Gen");
        }
        // Both stages append tasks. Only their transient compacted draw indices are recycled.
        renderer->CreatePass(
            inspectVisibility ? "Visibility debug" : "Material resolve", RHIDeviceQueueType::Graphics, 0u,
            [=](PassHandle p, Renderer* r)
            {
                constexpr auto stage = RHIPipelineStageBits::ComputeShader;
                auto shader = inspectVisibility ? "Data/Shaders/ECSVisibilityDebug.spv" : "Data/Shaders/ECSMaterialResolve.spv";
                r->BindShader(p, RHIShaderStageBits::Compute, "main", r->GetApplication()->ResolveRelativePathBase(shader),
                              inspectVisibility ? Span<const char>{} : AsBytes(AsSpan(resolveFlags)));
                r->BindTextureSRV(p, visibility, "visibility", stage, idView);
                r->BindBufferUniform(p, GlobalUBO, stage, "globalParams");
                r->BindBufferStorageRead(p, opaque.tasks, stage, "inTasks");
                r->BindBufferStorageRead(p, InstanceBuffer, stage, "instances");
                r->BindBufferStorageRead(p, PrimitiveBuffer, stage, "primitive");
                r->BindBufferStorageRead(p, DynamicPrimitiveBuffer, stage, "dynamicPrimitives");
                r->BindTextureUAV(p, InstanceIDBuffer, "instanceID", stage, idView);
                r->BindTextureUAV(p, GBufferRT0, inspectVisibility ? "debugOutput" : "baseColorRoughness", stage,
                    {.format = RHIResourceFormat::R8G8B8A8Unorm, .range = RHITextureSubresourceRange::Create()});
                if (inspectVisibility) return;
                r->BindBufferStorageRead(p, MaterialBuffer, stage, "materials");
                r->BindTextureSampler(p, TexSampler, "textureSampler");
                r->BindDescriptorSetRead(p, "gTextures2D", gpu.textures2D->GetDescriptorSetLayout());
                r->BindTextureUAV(p, GBufferRT1, "normalMetallic", stage,
                    {.format = kGBufferNormalFormat, .range = RHITextureSubresourceRange::Create()});
                r->BindTextureUAV(p, GBufferRT2, "emission", stage,
                    {.format = emissionFormat, .range = RHITextureSubresourceRange::Create()});
            },
            [=](PassHandle p, Renderer* r, RHICommandList* cmd)
            {
                r->CmdSetPipeline(p, cmd);
                if (!inspectVisibility)
                    r->CmdBindDescriptorSet(p, cmd, "gTextures2D", gpu.textures2D->GetDescriptorSet());
                r->CmdDispatch(p, cmd, {w, h, 1});
            });
        if (overdraw)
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
        out.instanceID = InstanceIDBuffer;
        if (inspectVisibility)
        {
            out.debugOutput = GBufferRT0;
            return;
        }
        out.baseColorRoughness = GBufferRT0;
        out.normalMetallic = GBufferRT1;
        if (cfg.probeDebug >= 7) // The Editor supplies a separate bake diagnostic pass over the G-buffer.
            return;
        ResourceHandle DebugOutput = kInvalidHandle;
        // Debug views
        if (overdraw)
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
            if (layered || (useRTShadows && cfg.EffectiveRasterLocalLightPeriod()))
                BuildGPUSceneLightBVHRefitPasses(renderer, gpu, GlobalUBO);
            if (useRTShadows)
            {
                direct = BuildRasterDirect(effectCtx, gpu, LUTSampler);
                out.directDiffuse = direct.diffuse;
                out.directSpecular = direct.specular;
                if (direct.neeATFeedback.IsValid())
                {
                    out.neeATFeedback = direct.neeATFeedback;
                    out.neeATExtent = direct.extent;
                }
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
            const bool fog = !disableRT && gpu.volumeBuffer != kInvalidHandle;
            // Only the final lighting writer can apply extinction and in-scattering.
            const bool fuseFog = fog && !screenLighting && !cfg.froxel.display && (cfg.froxel.enabled || layered);
            Froxel::Field field{};
            auto fogDepth = cullOcclusion ? Froxel::DepthPyramid{HIZ.Current(), HIZSampler, HIZMips} : Froxel::DepthPyramid{};
            if (fuseFog)
                BuildFogVolumePass(renderer, globals, gpu, cfg, false, out, fogDepth, &field, FogComposite::Lighting);
            renderer->CreatePass(
                "Lighting", RHIDeviceQueueType::Graphics, 0u,
                [=](PassHandle self, Renderer* r)
                {
                    uint32_t lightingFlags = lightingViewFlags |
                        (hasAmbientOcclusion ? to_integer(ViewFlagsBits::EnableRasterAmbientOcclusion) : 0u);
                    String shader;
                    if (probeLighting)
                    {
                        shader = Format("Data/Shaders/ECSLighting_Probes{}{}{}{}.spv", giLayers ? "GI" : "",
                                        separateEnvironment ? "Reflections" : "", exactProbes ? "Exact" : "",
                                        fuseFog ? "Fog" : "");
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
                        shader = fuseFog ? "Data/Shaders/ECSLighting_Fog.spv" :
                                 separateEnvironment ? "Data/Shaders/ECSLighting_Reflections.spv" :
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
                    if (fuseFog)
                    {
                        Froxel::BindField(r, self, field, RHIPipelineStageBits::ComputeShader);
                        r->BindPushConstant(self, RHIShaderStageBits::Compute, 0, sizeof(FroxelGrid));
                    }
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
                                          {.format = emissionFormat,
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
                    if (fuseFog)
                        r->CmdSetPushConstant(self, cmd, RHIShaderStageBits::Compute, 0, field.params.grid);
                    r->CmdDispatch(self, cmd, {w, h, 1});
                });
            if (useRelax)
                out.motionVectors = BuildGeometryMotionVectors(renderer, gpu, out);
            if (screenLighting)
            {
                // Fog and AfterLighting extensions may modify the AOVs, including in place.
                const bool combine = sceneColor && !fog && !layered &&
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
            if (fog || layered)
            {
                out.diffuse = effectCtx.diffuse;
                out.specular = effectCtx.specular;
                if (fog && !fuseFog)
                    BuildFogVolumePass(renderer, globals, gpu, cfg, useRTShadows, out, fogDepth, layered ? &field : nullptr);
                if (layered)
                    BuildRasterLayers(renderer, globals, gpu, cfg, queues, useRTShadows, field, LUTSampler,
                                      reflectionSampler, cullOcclusion ? currentHiZ : previousHiZ, out);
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
