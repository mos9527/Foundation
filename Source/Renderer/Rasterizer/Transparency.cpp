#include "Transparency.hpp"
#include "FrontLayer.hpp"
#include "ProbeLighting.hpp"
#include "../Shaders/RasterParams.h"

namespace
{
    constexpr auto warpBytes = sizeof(uint32_t) * (kOITDepthBins + 1);
    constexpr auto kCS = RHIShaderStageBits::Compute;
    constexpr auto kCompute = RHIPipelineStageBits::ComputeShader;
    constexpr auto kPS = RHIShaderStageBits::Fragment;
    constexpr auto kPixel = RHIPipelineStageBits::FragmentShader;
    constexpr auto kLayerFormat = RHIResourceFormat::R16G16B16A16SignedFloat;
    struct Draw
    {
        FroxelGrid grid, fog;
        uint32_t localLights, display, capacity, gridShading, stats, backLayer;
    };
    static_assert(sizeof(Draw) == 88);

    // Keep temporal reconstruction, lighting and Hi-Z on the original opaque surface.
    void SeedPicking(Renderer* renderer, bool const* active, RendererOutputs& out)
    {
        using enum RHITextureUsageBits;
        auto usage = TransferDestination | SampledImage | TransferSource;
        RHIExtent3D size{out.extent.x, out.extent.y, 1};
        out.pickInstanceID = renderer->CreateResource("Pick IDs",
            RHITextureDesc{.usage = usage | RenderTarget, .extent = size, .format = RHIResourceFormat::R32Uint});
        out.pickDepth = renderer->CreateResource("Pick depth",
            RHITextureDesc{.usage = usage | DepthStencil, .extent = size, .format = RHIResourceFormat::D32SignedFloat});
        auto color = RHITextureSubresourceRange::Create();
        auto depth = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth);
        renderer->CreatePass("Seed picking", RHIDeviceQueueType::Graphics, 0u,
            [=](PassHandle p, Renderer* r)
            {
                r->BindTextureCopySrc(p, out.instanceID, color);
                r->BindTextureCopySrc(p, out.depth, depth);
                r->BindTextureCopyDst(p, out.pickInstanceID, color);
                r->BindTextureCopyDst(p, out.pickDepth, depth);
            },
            [=](PassHandle, Renderer* r, RHICommandList* cmd)
            {
                if (!*active) return;
                auto copy = [&](ResourceHandle src, ResourceHandle dst, RHITextureSubresourceLayer layer)
                {
                    cmd->CopyImage(r->DerefResource(src).Get<RHITexture*>(), RHITextureLayout::TransferSrc,
                                   r->DerefResource(dst).Get<RHITexture*>(), RHITextureLayout::TransferDst,
                                   {{{.srcLayer = layer, .dstLayer = layer, .extent = size}}});
                };
                copy(out.instanceID, out.pickInstanceID, color.layer);
                copy(out.depth, out.pickDepth, depth.layer);
            });
    }

    void PickLayer(Renderer* renderer, RendererResources const& gpu, RendererOutputs const& out,
                   RasterDrawQueue queue, ResourceHandle sampler, bool const* active)
    {
        renderer->CreatePass(queue.id == RasterQueue::Transmission ? "Pick transmission" : "Pick blended alpha",
            RHIDeviceQueueType::Graphics, 0u,
            [=](PassHandle p, Renderer* r)
            {
                queue.Bind(r, p, gpu, out.globalUBO);
                r->BindShader(p, kPS, "fragMain", r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ETransparency_Pick.spv"));
                r->BindTextureSampler(p, sampler, "materialSampler");
                r->BindDescriptorSetRead(p, "gTextures2D", gpu.textures2D->GetDescriptorSetLayout());
                r->BindTextureRTV(p, out.pickInstanceID,
                    {.format = RHIResourceFormat::R32Uint, .range = RHITextureSubresourceRange::Create()});
                r->BindTextureDSV(p, out.pickDepth, {.format = RHIResourceFormat::D32SignedFloat,
                    .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
                r->PassSetRasterizerFlags(p, {.cullMode = RHIPipelineState::PipelineStateDesc::Rasterizer::CullNone}, {});
            },
            [=](PassHandle p, Renderer* r, RHICommandList* cmd)
            {
                if (!*active) return;
                r->CmdBeginGraphics(p, cmd, out.extent, {{{RHIAttachmentLoadOp::Load}}}, {RHIAttachmentLoadOp::Load});
                r->CmdSetPipeline(p, cmd);
                r->CmdBindDescriptorSet(p, cmd, "gTextures2D", gpu.textures2D->GetDescriptorSet());
                cmd->SetViewport(0, 0, out.extent.x, out.extent.y, 0, 1, true)
                    .SetScissor(0, 0, out.extent.x, out.extent.y);
                queue.Draw(r, cmd);
                cmd->EndGraphics();
            });
    }

    struct PreparedLayer
    {
        RasterDrawQueue queue;
        FroxelGrid grid;
        ResourceHandle events;
    };

    struct TransmissionLayer
    {
        ResourceHandle diffuse{kInvalidHandle}, specular{kInvalidHandle};
    };

    PreparedLayer PrepareLayer(Renderer* renderer, RendererUBO* globals, RendererResources const& gpu,
                               RendererConfig const& cfg, RasterQueue id, Froxel::DepthPyramid hiz,
                               RendererOutputs const& input)
    {
        bool const transmission = id == RasterQueue::Transmission;
        bool const av = !transmission && cfg.transparency == RasterTransparency::AVBOIT;
        auto const label = transmission ? "Transmission" : "Transparency";
        FroxelGrid grid = av ? Froxel::MakeVisibilityGrid(input.extent, cfg.oitTileSize, cfg.oitSlices, cfg.oitRange)
                             : FroxelGrid{};
        auto events = renderer->CreateResource(Format("{} depth intervals", label),
            RHIBufferDesc{.usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::TransferDestination,
                          .size = av ? warpBytes : sizeof(uint32_t)});
        auto queue = BuildRasterQueue(renderer, globals, gpu, input.globalUBO, cfg.cullFlags, hiz,
                                      {id, label, !av, av && cfg.oitAdaptive ? grid.range : 0.f}, events);
        return {queue, grid, events};
    }
} // namespace

static void BuildLayer(Renderer* renderer, RendererResources const& gpu, RendererConfig const& cfg,
                       PreparedLayer prepared, PassHandle frontReady, bool shadows, Froxel::Field fog, ResourceHandle sampler,
                       ResourceHandle lutSampler, ResourceHandle reflectionSampler,
                       RasterTransparencyCapture* capture, RendererOutputs& out, TransmissionLayer* pending,
                       ResourceHandle* sceneColor)
{
    auto const input = out;
    auto const [queue, grid, events] = prepared;
    bool const transmission = queue.id == RasterQueue::Transmission;
    // Select the non-RT shader and omit the TLAS binding, including on forward fallback.
    shadows = shadows && (!transmission || cfg.transmissionShadows);
    bool const av = !transmission && cfg.transparency == RasterTransparency::AVBOIT;
    bool const additive = av && gpu.scene->HasRasterAdditive();
    bool const hasFog = fog.params.grid.width != 0;
    bool const probes = gpu.probeVolumeBuffer != kInvalidHandle;
    bool const match = input.front.matches != kInvalidHandle;
    bool const replay = input.front.statistics != kInvalidHandle &&
                        (gpu.scene->GetRasterFrontQueues() & RasterQueueBit(queue.id));
    bool const full = replay && input.front.directDiffuse != kInvalidHandle;
    auto const label = transmission ? "Transmission" : "Transparency";
    // Reference capture records individual full-resolution fragments.
    bool const reduced = av && cfg.oitGridShading && !capture;
    const RHIExtent2D gridExtent{grid.width, grid.height};
    const auto shadingExtent = reduced ? gridExtent : input.extent;
    auto color = RHITextureSubresourceRange::Create();
    RHITextureViewDesc layer{.format = kLayerFormat, .range = color};
    RHITextureViewDesc depth{.format = RHIResourceFormat::D32SignedFloat,
                             .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)};
    RHITextureDesc target{.usage = RHITextureUsageBits::RenderTarget | RHITextureUsageBits::SampledImage,
                          .extent = {shadingExtent.x, shadingExtent.y, 1},
                          .format = kLayerFormat};
    // When writing a third (scene color) target, reuse the full-size FP16 transmission
    // attachments as the two AOVs. Both reads are local to the current pixel.
    const bool reuse = pending && sceneColor;
    if (reuse && transmission)
        target.usage |= RHITextureUsageBits::StorageImage | RHITextureUsageBits::TransferSource;
    auto d = renderer->CreateResource(Format("{} diffuse and weight", label), target);
    auto add = additive ? renderer->CreateResource("AVBOIT additive", target) : kInvalidHandle;
    if (capture)
        target.usage |= RHITextureUsageBits::TransferSource;
    auto s = renderer->CreateResource(Format("{} specular and attenuation", label), target);
    uint32_t capacity = 0;
    ResourceHandle fragments = kInvalidHandle;
    if (capture)
    {
        capture->grid = av;
        capacity = capture->capacity;
        CHECK(capacity && capacity < 4u * 1024 * 1024);
        fragments = renderer->CreateResource("Transparent fragment list",
                                             RHIBufferDesc{.usage = RHIBufferUsageBits::StorageBuffer |
                                                               RHIBufferUsageBits::TransferDestination |
                                                               RHIBufferUsageBits::TransferSource,
                                                           .size = capture->Bytes()});
        capture->fragments = fragments;
        capture->backgroundDiffuse = input.diffuse;
        capture->backgroundSpecular = input.specular;
        capture->attenuation = s;
        renderer->CreatePass(
            "Clear fragment counter", RHIDeviceQueueType::Graphics, 0u,
            [=](PassHandle p, Renderer* r) { r->BindBufferCopyDst(p, fragments); },
            [=](PassHandle, Renderer* r, RHICommandList* cmd)
            {
                const uint32_t zero = 0;
                cmd->UpdateBuffer(r->DerefResource(fragments).Get<RHIBuffer*>(), 0, AsBytes(AsSpan(zero)));
            });
    }
    ResourceHandle optical = kInvalidHandle, warp = kInvalidHandle, splatTarget = kInvalidHandle;
    if (av)
    {
        auto usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::TransferDestination;
        optical = renderer->CreateResource(
            "AVBOIT optical depth",
            RHIBufferDesc{.usage = usage, .size = sizeof(uint32_t) * grid.width * grid.height * grid.slices});
        warp = renderer->CreateResource("AVBOIT depth mapping", RHIBufferDesc{.usage = usage, .size = warpBytes});
        splatTarget = renderer->CreateResource("AVBOIT splat attachment",
                                               RHITextureDesc{.usage = RHITextureUsageBits::RenderTarget,
                                                              .extent = {grid.width, grid.height, 1},
                                                              .format = RHIResourceFormat::R8Unorm});
        renderer->CreatePass(
            "AVBOIT clear and remap", RHIDeviceQueueType::Graphics, 0u,
            [=](PassHandle p, Renderer* r)
            {
                r->BindBufferCopyDst(p, optical);
                r->BindShader(p, kCS, "main", r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSOITRemap.spv"));
                r->BindBufferStorageRead(p, events, kCompute, "depthEvents");
                r->BindBufferUnordered(p, warp, kCompute, "depthWarp");
            },
            [=](PassHandle p, Renderer* r, RHICommandList* cmd)
            {
                cmd->FillBuffer(r->DerefResource(optical).Get<RHIBuffer*>(), 0u);
                r->CmdSetPipeline(p, cmd);
                cmd->Dispatch(1, 1, 1);
            });
    }

    auto drawPass = [=](bool splat)
    {
        const RHIExtent2D extent = splat ? gridExtent : shadingExtent;
        bool const sampleDepth = splat || reduced || transmission;
        renderer->CreatePass(
            splat ? "AVBOIT splat" : av ? "AVBOIT shading" : transmission ? "Screen-space transmission" : "Forward transparency",
            RHIDeviceQueueType::Graphics, 0u,
            [=](PassHandle p, Renderer* r)
            {
                // Keep capture-only diagnostics in the same order as the lighting path.
                if (!splat && frontReady != kInvalidHandle)
                    r->BindPass(p, frontReady);
                queue.Bind(r, p, gpu, input.globalUBO);
                auto shader = r->GetApplication()->ResolveRelativePathBase(
                    splat ? String("Data/Shaders/ETransparency_Splat.spv")
                          : Format("Data/Shaders/ETransparency_{}_{}{}{}_{}.spv",
                                   transmission ? "Transmission" : additive ? "AVBOITAdd" : av ? "AVBOIT" : "Forward",
                                   int(hasFog), int(shadows), int(probes),
                                   full ? "Full" : replay ? "Back" : match ? "Match" : capacity ? "Capture" : reduced ? "Reduced" : "Normal"));
                if (probes && !splat)
                {
                    uint32_t options = (gpu.scene->HasNormalizedReflections() ? kProbeNormalize : 0u) |
                                       (cfg.probeSpecularOcclusion ? kProbeSkyOcclusion : 0u);
                    r->BindShader(p, kPS, "fragMain", shader, AsBytes(AsSpan(options)));
                    BindProbeField(r, p, gpu, lutSampler, false, kPixel);
                }
                else
                    r->BindShader(p, kPS, "fragMain", shader);
                r->BindTextureSampler(p, sampler, "materialSampler");
                r->BindDescriptorSetRead(p, "gTextures2D", gpu.textures2D->GetDescriptorSetLayout());
                if (av)
                    r->BindBufferStorageRead(p, warp, kPixel, "depthWarp");
                if (sampleDepth)
                    r->BindTextureSRV(p, input.depth, "sceneDepth", kPixel, depth);
                if (splat)
                {
                    r->BindBufferUnordered(p, optical, kPixel, "opticalDepth");
                    r->BindTextureRTV(p, splatTarget, {.format = RHIResourceFormat::R8Unorm, .range = color});
                }
                else
                {
                    r->BindTextureSampler(p, lutSampler, "gLutSampler");
                    r->BindTextureSampler(p, reflectionSampler, "reflectionSampler");
                    r->BindDescriptorSetRead(p, "gTexturesCube", gpu.texturesCube->GetDescriptorSetLayout());
                    r->BindBufferStorageRead(p, gpu.reflectionProbeBuffer, kPixel, "reflectionProbes");
                    if (!sampleDepth)
                        r->BindTextureDSV(p, input.depth, depth, true);
                    if (transmission)
                    {
                        RHITextureViewDesc hdr{.format = input.aovFormat, .range = color};
                        r->BindTextureSRV(p, input.diffuse, "opaqueDiffuse", kPixel, hdr);
                        r->BindTextureSRV(p, input.specular, "opaqueSpecular", kPixel, hdr);
                    }
                    if (match || replay)
                    {
                        if (match || full)
                        {
                            RHITextureViewDesc id{.format = RHIResourceFormat::R32Uint, .range = color};
                            r->BindTextureSRV(p, input.front.instance, "frontInstance", kPixel, id);
                            r->BindTextureSRV(p, input.front.primitive, "frontPrimitive", kPixel, id);
                        }
                        r->BindTextureSRV(p, input.front.depth, "frontDepth", kPixel, depth);
                        if (full)
                        {
                            r->BindTextureSRV(p, input.front.directDiffuse, "frontDiffuse", kPixel, layer);
                            r->BindTextureSRV(p, input.front.directSpecular, "frontSpecular", kPixel, layer);
                        }
                        if (replay)
                            r->BindBufferUnordered(p, input.front.statistics, kPixel, "frontStats");
                        else
                            r->BindBufferUnordered(p, input.front.matches, kPixel, "frontMatches");
                    }
                    if (capacity)
                        r->BindBufferUnordered(p, fragments, kPixel, "fragments");
                    r->BindBufferStorageRead(p, gpu.lightBuffer, kPixel, "lights");
                    r->BindBufferStorageRead(p, gpu.lightBVHNodeBuffer, kPixel, "lightBVHNodes");
                    r->BindBufferStorageRead(p, gpu.lightBVHLightIndexBuffer, kPixel, "lightBVHLightIndices");
                    if (shadows)
                        r->BindAccelerationStructureSRV(p, gpu.tlas, kPixel, "scene");
                    if (av)
                        r->BindBufferStorageRead(p, optical, kPixel, "visibility");
                    if (hasFog)
                        Froxel::BindField(r, p, fog, kPixel);
                    using Blend = RHIPipelineState::PipelineStateDesc::Attachment::Blending;
                    Blend blend = av ? Blend::GetAdditiveBlending() : Blend::GetAlphaBlending();
                    blend.srcColorBlendFactor = Blend::One;
                    r->BindTextureRTV(p, d, layer, blend);
                    r->BindTextureRTV(p, s, layer, blend);
                    if (additive)
                        r->BindTextureRTV(p, add, layer, blend);
                }
                r->BindPushConstant(p, kPS, 0, sizeof(Draw));
                using Raster = RHIPipelineState::PipelineStateDesc::Rasterizer;
                r->PassSetRasterizerFlags(p, {.cullMode = Raster::CullNone}, {.depthTest = !sampleDepth, .depthWrite = false});
            },
            [=](PassHandle p, Renderer* r, RHICommandList* cmd)
            {
                if (splat)
                    r->CmdBeginGraphics(p, cmd, extent, {{{RHIAttachmentLoadOp::DontCare}}});
                else if (additive)
                    r->CmdBeginGraphics(p, cmd, extent, {{{RHIAttachmentLoadOp::Clear, {}},
                                                         {RHIAttachmentLoadOp::Clear, {}},
                                                         {RHIAttachmentLoadOp::Clear, {}}}});
                else
                    r->CmdBeginGraphics(p, cmd, extent,
                                        {{{RHIAttachmentLoadOp::Clear, {}}, {RHIAttachmentLoadOp::Clear, {}}}});
                r->CmdSetPipeline(p, cmd);
                r->CmdBindDescriptorSet(p, cmd, "gTextures2D", gpu.textures2D->GetDescriptorSet());
                if (!splat)
                {
                    r->CmdBindDescriptorSet(p, cmd, "gTexturesCube", gpu.texturesCube->GetDescriptorSet());
                    if (probes)
                        r->CmdBindDescriptorSet(p, cmd, "gTextures3D", gpu.textures3D->GetDescriptorSet());
                }
                cmd->SetViewport(0, 0, extent.x, extent.y, 0, 1, true).SetScissor(0, 0, extent.x, extent.y);
                r->CmdSetPushConstant(p, cmd, kPS, 0,
                                      Draw{grid, fog.params.grid, gpu.scene->GetLocalLightCount(), cfg.oitView,
                                           capacity, reduced, cfg.frontStatistics, uint32_t(cfg.backLayer)});
                queue.Draw(r, cmd);
                cmd->EndGraphics();
            });
    };
    if (av)
    {
        drawPass(true);
        renderer->CreatePass(
            "AVBOIT visibility", RHIDeviceQueueType::Graphics, 0u,
            [=](PassHandle p, Renderer* r)
            {
                r->BindShader(p, kCS, "main",
                              r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSOITScan.spv"));
                r->BindBufferUnordered(p, optical, kCompute, "opticalDepth");
                r->BindPushConstant(p, kCS, 0, sizeof(grid));
            },
            [=](PassHandle p, Renderer* r, RHICommandList* cmd)
            {
                r->CmdSetPipeline(p, cmd);
                r->CmdSetPushConstant(p, cmd, kCS, 0, grid);
                r->CmdDispatch(p, cmd, {grid.width, grid.height, 1});
            });
    }
    drawPass(false);
    if (cfg.rasterPickActive)
        PickLayer(renderer, gpu, out, queue, sampler, cfg.rasterPickActive);

    // Only transmission samples the opaque background. The next layer can blend both pairs in order.
    if (transmission && pending)
    {
        *pending = {d, s};
        return;
    }
    const auto previous = pending ? *pending : TransmissionLayer{};
    constexpr auto clamp = RHIDeviceSampler::SamplerDesc::AddressMode::ClampToEdge;
    auto upsample = reduced ? renderer->CreateSampler({.addressMode = {.u = clamp, .v = clamp}}) : kInvalidHandle;
    target.extent = {input.extent.x, input.extent.y, 1};
    target.format = out.aovFormat;
    target.usage |= RHITextureUsageBits::StorageImage | RHITextureUsageBits::TransferSource;
    out.diffuse = reuse ? previous.diffuse : renderer->CreateResource(Format("{} composite diffuse", label), target);
    out.specular = reuse ? previous.specular : renderer->CreateResource(Format("{} composite specular", label), target);
    const auto combined = sceneColor ? renderer->CreateResource("Raster scene color", target) : kInvalidHandle;
    if (sceneColor)
        *sceneColor = combined;
    renderer->CreatePass(
        Format("{} resolve", label), RHIDeviceQueueType::Graphics, 0u,
        [=](PassHandle p, Renderer* r)
        {
            auto path = Format("Data/Shaders/ECSOITResolve{}{}{}.spv",
                               additive ? (reduced ? "_AddReduced" : "_Add") : (reduced ? "_Reduced" : ""),
                               previous.diffuse != kInvalidHandle ? "_Transmission" : "",
                               combined != kInvalidHandle ? "_Color" : "");
            uint32_t gridResolve = av;
            r->BindShader(p, kCS, "main", r->GetApplication()->ResolveRelativePathBase(path), AsBytes(AsSpan(gridResolve)));
            if (reduced)
                r->BindTextureSampler(p, upsample, "layerSampler");
            r->BindBufferUniform(p, input.globalUBO, kCompute, "globalParams");
            RHITextureViewDesc hdr{.format = input.aovFormat, .range = color};
            r->BindTextureSRV(p, input.diffuse, "inputDiffuse", kCompute, hdr);
            r->BindTextureSRV(p, input.specular, "inputSpecular", kCompute, hdr);
            r->BindTextureSRV(p, d, "layerDiffuse", kCompute, layer);
            r->BindTextureSRV(p, s, "layerSpecular", kCompute, layer);
            if (previous.diffuse != kInvalidHandle && !reuse)
            {
                r->BindTextureSRV(p, previous.diffuse, "transmissionDiffuse", kCompute, layer);
                r->BindTextureSRV(p, previous.specular, "transmissionSpecular", kCompute, layer);
            }
            if (additive)
                r->BindTextureSRV(p, add, "layerAdditive", kCompute, layer);
            r->BindTextureUAV(p, out.diffuse, "diffuse", kCompute, hdr);
            r->BindTextureUAV(p, out.specular, "specular", kCompute, hdr);
            if (combined != kInvalidHandle)
                r->BindTextureUAV(p, combined, "sceneColor", kCompute, hdr);
        },
        [=](PassHandle p, Renderer* r, RHICommandList* cmd)
        {
            r->CmdSetPipeline(p, cmd);
            r->CmdDispatch(p, cmd, {input.extent.x, input.extent.y, 1});
        });
}

void BuildRasterLayers(Renderer* renderer, RendererUBO* globals, RendererResources const& gpu,
                       RendererConfig const& cfg, uint32_t queues, bool shadows, Froxel::Field fog,
                       ResourceHandle lutSampler, ResourceHandle reflectionSampler, Froxel::DepthPyramid hiz,
                       RendererOutputs& out, ResourceHandle* sceneColor)
{
    if (cfg.rasterPickActive)
        SeedPicking(renderer, cfg.rasterPickActive, out);

    auto sampler = renderer->CreateSampler(MakeTextureSamplerDesc(cfg));
    PreparedLayer layers[2]{};
    RasterDrawQueue front[2]{};
    uint32_t count = 0, eligible = 0;
    for (auto id : {RasterQueue::Transmission, RasterQueue::Transparency})
    {
        if (!(queues & RasterQueueBit(id))) continue;
        auto& layer = layers[count++];
        layer = PrepareLayer(renderer, globals, gpu, cfg, id, hiz, out);
        if (gpu.scene->GetRasterFrontQueues() & RasterQueueBit(id))
            front[eligible++] = layer.queue;
    }

    // Keep the reduced grid and the independent fragment-list reference on their original paths.
    PassHandle frontReady = kInvalidHandle;
    if (eligible && cfg.UsesFrontLayer())
        frontReady = CaptureFrontLayer(renderer, globals, gpu, cfg, out, sampler, {front, eligible}, shadows);
    // Reference capture exposes the intermediate background to the caller.
    TransmissionLayer transmission;
    const bool merge = count == 2 && !cfg.oitCapture;
    // The paired color variant reads and overwrites FP16 attachments. For packed
    // AOVs, leave any requested scene color to the regular postprocess pass.
    if (merge && out.aovFormat != kLayerFormat)
        sceneColor = nullptr;
    for (uint32_t i = 0; i < count; ++i)
        BuildLayer(renderer, gpu, cfg, layers[i], frontReady, shadows, fog, sampler, lutSampler, reflectionSampler,
                   i + 1 == count ? cfg.oitCapture : nullptr, out, merge ? &transmission : nullptr,
                   merge || i + 1 == count ? sceneColor : nullptr);
    if (out.front.matches != kInvalidHandle)
        VisualizeFrontMatches(renderer, out);
}
