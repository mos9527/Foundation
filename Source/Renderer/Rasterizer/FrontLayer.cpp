#include "FrontLayer.hpp"

namespace
{
    using enum RHIResourceFormat;
    constexpr auto kCompute = RHIPipelineStageBits::ComputeShader;
    constexpr auto kGraphics = RHIDeviceQueueType::Graphics;

    RHITextureViewDesc Color(RHIResourceFormat format)
    {
        return {.format = format, .range = RHITextureSubresourceRange::Create()};
    }
}

// A single peel of eligible interfaces (Everitt, 2001), with evaluated guides in the spirit
// of Lumen's front-layer translucency (Wright et al., SIGGRAPH 2022, slides 189–190).
PassHandle CaptureFrontLayer(Renderer* renderer, RendererResources const& gpu, RendererOutputs& out,
                             ResourceHandle sampler, Span<const RasterDrawQueue> queues, bool checkMatches)
{
    using enum RHITextureUsageBits;
    auto& front = out.front;
    auto extent = out.extent;
    RHIExtent3D size{extent.x, extent.y, 1};
    auto depth = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth);
    auto opaque = out.depth;
    front.depth = renderer->CreateResource("Front depth",
        RHITextureDesc{.usage = TransferDestination | SampledImage | TransferSource | DepthStencil,
                       .extent = size, .format = D32SignedFloat});
    renderer->CreatePass("Seed front depth", kGraphics, 0u,
        [=](PassHandle p, Renderer* r)
        {
            r->BindTextureCopySrc(p, opaque, depth);
            r->BindTextureCopyDst(p, front.depth, depth);
        },
        [=](PassHandle, Renderer* r, RHICommandList* cmd)
        {
            cmd->CopyImage(r->DerefResource(opaque).Get<RHITexture*>(), RHITextureLayout::TransferSrc,
                           r->DerefResource(front.depth).Get<RHITexture*>(), RHITextureLayout::TransferDst,
                           {{{.srcLayer = depth.layer, .dstLayer = depth.layer, .extent = size}}});
        });

    auto guide = [&](const char* label, RHIResourceFormat format)
    {
        return renderer->CreateResource(label, RHITextureDesc{.usage = RenderTarget | SampledImage | TransferSource,
                                                             .extent = size, .format = format});
    };
    front.instance = guide("Front instance + 1", R32Uint);
    front.primitive = guide("Front primitive", R32Uint);
    front.baseRoughness = guide("Front base and roughness", R16G16B16A16SignedFloat);
    front.normalMetallicTransmission = guide("Front normal, metallic and transmission", R16G16B16A16SignedFloat);
    front.iorCoverage = guide("Front IOR and coverage", R16G16SignedFloat);
    auto load = RHIAttachmentLoadOp::Clear;
    for (auto queue : queues)
    {
        bool tx = queue.id == RasterQueue::Transmission;
        renderer->CreatePass(tx ? "Front transmission" : "Front transparency", kGraphics, 0u,
            [=](PassHandle p, Renderer* r)
            {
                queue.Bind(r, p, gpu, out.globalUBO);
                r->BindShader(p, RHIShaderStageBits::Fragment, "fragMain", r->GetApplication()->ResolveRelativePathBase(
                    tx ? "Data/Shaders/ETransparency_Front_Transmission.spv" : "Data/Shaders/ETransparency_Front_Transparency.spv"));
                r->BindTextureSampler(p, sampler, "materialSampler");
                r->BindDescriptorSetRead(p, "gTextures2D", gpu.textures2D->GetDescriptorSetLayout());
                r->BindTextureRTV(p, front.instance, Color(R32Uint));
                r->BindTextureRTV(p, front.primitive, Color(R32Uint));
                r->BindTextureRTV(p, front.baseRoughness, Color(R16G16B16A16SignedFloat));
                r->BindTextureRTV(p, front.normalMetallicTransmission, Color(R16G16B16A16SignedFloat));
                r->BindTextureRTV(p, front.iorCoverage, Color(R16G16SignedFloat));
                r->BindTextureDSV(p, front.depth, {.format = D32SignedFloat, .range = depth});
                r->PassSetRasterizerFlags(p, {.cullMode = RHIPipelineState::PipelineStateDesc::Rasterizer::CullNone}, {});
            },
            [=](PassHandle p, Renderer* r, RHICommandList* cmd)
            {
                r->CmdBeginGraphics(p, cmd, extent, {{{load, {}}, {load, {}}, {load, {}}, {load, {}}, {load, {}}}},
                                    {RHIAttachmentLoadOp::Load});
                r->CmdSetPipeline(p, cmd);
                r->CmdBindDescriptorSet(p, cmd, "gTextures2D", gpu.textures2D->GetDescriptorSet());
                cmd->SetViewport(0, 0, extent.x, extent.y, 0, 1, true).SetScissor(0, 0, extent.x, extent.y);
                queue.Draw(r, cmd);
                cmd->EndGraphics();
            });
        load = RHIAttachmentLoadOp::Load;
    }

    // Scan final IDs so overdraw and rejected fragments cannot mark empty tiles.
    front.tiles = renderer->CreateResource("Front occupied tiles",
        RHIBufferDesc{.usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::TransferSource,
                      .size = sizeof(uint32_t) * ((extent.x + 7) / 8) * ((extent.y + 7) / 8)});
    auto ready = renderer->CreatePass("Front occupied tiles", kGraphics, 0u,
        [=](PassHandle p, Renderer* r)
        {
            r->BindShader(p, RHIShaderStageBits::Compute, "main",
                          r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSFrontTiles.spv"));
            r->BindTextureSRV(p, front.instance, "frontInstance", kCompute, Color(R32Uint));
            r->BindBufferUnordered(p, front.tiles, kCompute, "frontTiles");
        },
        [=](PassHandle p, Renderer* r, RHICommandList* cmd)
        {
            r->CmdSetPipeline(p, cmd);
            r->CmdDispatch(p, cmd, size);
        });

    if (!checkMatches) return ready;
    front.matches = renderer->CreateResource("Front replay counts",
        RHIBufferDesc{.usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::TransferDestination,
                      .size = sizeof(uint32_t) * extent.x * extent.y});
    renderer->CreatePass("Clear front matches", kGraphics, 0u,
        [=](PassHandle p, Renderer* r) { r->BindBufferCopyDst(p, front.matches); },
        [=](PassHandle, Renderer* r, RHICommandList* cmd)
        {
            cmd->FillBuffer(r->DerefResource(front.matches).Get<RHIBuffer*>(), 0u);
        });
    return ready;
}

void VisualizeFrontMatches(Renderer* renderer, RendererOutputs& out)
{
    auto& front = out.front;
    RHIExtent3D size{out.extent.x, out.extent.y, 1};
    front.debug = renderer->CreateResource("Front match view",
        RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage |
                                   RHITextureUsageBits::TransferSource,
                       .extent = size, .format = R8G8B8A8Unorm});
    renderer->CreatePass("Front replay match", kGraphics, 0u,
        [=](PassHandle p, Renderer* r)
        {
            r->BindShader(p, RHIShaderStageBits::Compute, "main",
                          r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSFrontMatch.spv"));
            r->BindTextureSRV(p, front.instance, "frontInstance", kCompute, Color(R32Uint));
            r->BindBufferStorageRead(p, front.matches, kCompute, "frontMatches");
            r->BindTextureUAV(p, front.debug, "debugOutput", kCompute, Color(R8G8B8A8Unorm));
        },
        [=](PassHandle p, Renderer* r, RHICommandList* cmd)
        {
            r->CmdSetPipeline(p, cmd);
            r->CmdDispatch(p, cmd, size);
        });
}
