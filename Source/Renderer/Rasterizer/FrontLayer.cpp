#include "FrontLayer.hpp"
#include <Core/Hash.hpp>

namespace
{
    using enum RHIResourceFormat;
    constexpr auto kCompute = RHIPipelineStageBits::ComputeShader;
    constexpr auto kGraphics = RHIDeviceQueueType::Graphics;

    RHITextureViewDesc Color(RHIResourceFormat format)
    {
        return {.format = format, .range = RHITextureSubresourceRange::Create()};
    }

    struct History
    {
        TemporalResourceHandle instance, primitive, depth, normal, diffuse, specular;

        bool Valid(Renderer* r) const
        {
            return r->IsPreviousValid(instance) && r->IsPreviousValid(primitive) && r->IsPreviousValid(depth) &&
                   r->IsPreviousValid(normal) && r->IsPreviousValid(diffuse) && r->IsPreviousValid(specular);
        }
    };

    struct FrontParams { uint32_t localLights, frame, history, stats, transmissionShadows; };

    void CreateCounters(Renderer* renderer, RasterFrontGuides& front, bool stats)
    {
        front.statistics = renderer->CreateResource("Front direct counters",
            RHIBufferDesc{.usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::TransferDestination |
                                   RHIBufferUsageBits::TransferSource, .size = sizeof(RasterFrontStatistics)});
        if (stats)
            renderer->CreatePass("Clear front counters", kGraphics, 0u,
                [=](PassHandle p, Renderer* r) { r->BindBufferCopyDst(p, front.statistics); },
                [=](PassHandle, Renderer* r, RHICommandList* cmd)
                {
                    cmd->FillBuffer(r->DerefResource(front.statistics).Get<RHIBuffer*>(), 0u);
                });
    }

    PassHandle LightFront(Renderer* renderer, RendererUBO const* globals, RendererResources const& gpu,
                          RendererOutputs& out, ResourceHandle sampler, History history, bool shadows, bool stats,
                          bool transmissionShadows)
    {
        auto& front = out.front;
        RHIExtent3D size{out.extent.x, out.extent.y, 1};
        RHITextureDesc signal{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage |
                                      RHITextureUsageBits::TransferSource,
                              .extent = size, .format = R16G16B16A16SignedFloat};
        history.diffuse = renderer->CreateTemporalResource("Front direct diffuse and age", signal);
        history.specular = renderer->CreateTemporalResource("Front direct specular and age", signal);
        front.directDiffuse = history.diffuse.Current();
        front.directSpecular = history.specular.Current();
        auto camera = out.globalUBO;
        return renderer->CreatePass("Front direct lighting", kGraphics, 0u,
            [=](PassHandle p, Renderer* r)
            {
                auto path = shadows ? "Data/Shaders/ECSFrontDirect_RT.spv" : "Data/Shaders/ECSFrontDirect.spv";
                r->BindShader(p, RHIShaderStageBits::Compute, "main", r->GetApplication()->ResolveRelativePathBase(path));
                r->BindPushConstant(p, RHIShaderStageBits::Compute, 0, sizeof(FrontParams));
                r->BindBufferUniform(p, camera, kCompute, "globalParams");
                r->BindBufferStorageRead(p, gpu.instanceBuffer, kCompute, "instances");
                r->BindBufferStorageRead(p, gpu.previousPoseBuffer, kCompute, "previousPoses");
                r->BindBufferStorageRead(p, gpu.lightBuffer, kCompute, "lights");
                r->BindBufferStorageRead(p, gpu.lightBVHNodeBuffer, kCompute, "lightBVHNodes");
                r->BindBufferStorageRead(p, gpu.lightBVHLightIndexBuffer, kCompute, "lightBVHLightIndices");
                if (shadows)
                {
                    r->BindAccelerationStructureSRV(p, gpu.tlas, kCompute, "scene");
                    r->BindBufferStorageRead(p, gpu.materialBuffer, kCompute, "materials");
                    r->BindBufferStorageRead(p, gpu.primitiveBuffer, kCompute, "primitive");
                    r->BindBufferStorageRead(p, gpu.dynamicPrimitiveBuffer, kCompute, "dynamicPrimitives");
                    r->BindTextureSampler(p, sampler, "materialSampler");
                    r->BindDescriptorSetRead(p, "gTextures2D", gpu.textures2D->GetDescriptorSetLayout());
                }
                r->BindBufferStorageRead(p, front.tiles, kCompute, "frontTiles");
                r->BindBufferUnordered(p, front.statistics, kCompute, "frontStats");
                auto fp16 = Color(R16G16B16A16SignedFloat);
                RHITextureViewDesc depth{.format = D32SignedFloat,
                    .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)};
                auto pair = [&](TemporalResourceHandle h, const char* current, const char* previous, RHITextureViewDesc view)
                {
                    r->BindTextureSRV(p, h.Current(), current, kCompute, view);
                    r->BindTextureSRV(p, h.Previous(), previous, kCompute, view);
                };
                pair(history.instance, "frontInstance", "prevInstance", Color(R32Uint));
                pair(history.primitive, "frontPrimitive", "prevPrimitive", Color(R32Uint));
                pair(history.depth, "frontDepth", "prevDepth", depth);
                pair(history.normal, "frontNormal", "prevNormal", fp16);
                r->BindTextureSRV(p, front.baseRoughness, "frontBase", kCompute, fp16);
                r->BindTextureSRV(p, front.iorCoverage, "frontInterface", kCompute, Color(R16G16SignedFloat));
                r->BindTextureSRV(p, history.diffuse.Previous(), "prevDiffuse", kCompute, fp16);
                r->BindTextureSRV(p, history.specular.Previous(), "prevSpecular", kCompute, fp16);
                r->BindTextureUAV(p, front.directDiffuse, "nextDiffuse", kCompute, fp16);
                r->BindTextureUAV(p, front.directSpecular, "nextSpecular", kCompute, fp16);
            },
            [=, frame = UINT64_MAX, previous = UINT32_MAX, key = uint64_t{}]
            (PassHandle p, Renderer* r, RHICommandList* cmd) mutable
            {
                auto const& u = *globals;
                auto next = Core::FNV1a64(gpu.scene->GetReprojectionHistoryKey(), u.ptDenoiseHistoryEpoch,
                    u.cameraProjection, u.zNear, u.cameraTanHalfFov.x, u.cameraTanHalfFov.y, u.proj[2][2], u.proj[3][2],
                    u.dbgMaterialFlags, u.dbgViewFlags, u.rasterRTShadowBias, u.rasterMinLightTileIncidentEnergy);
                bool valid = frame != UINT64_MAX && frame + 1 == r->GetFrame() && previous + 1 == u.frameNumber &&
                             key == next && history.Valid(r);
                frame = r->GetFrame();
                previous = u.frameNumber;
                key = next;
                r->CmdSetPipeline(p, cmd);
                if (shadows) r->CmdBindDescriptorSet(p, cmd, "gTextures2D", gpu.textures2D->GetDescriptorSet());
                r->CmdSetPushConstant(p, cmd, RHIShaderStageBits::Compute, 0,
                                      FrontParams{gpu.scene->GetLocalLightCount(), uint32_t(frame), valid, stats,
                                                  transmissionShadows});
                r->CmdDispatch(p, cmd, size);
            });
    }
}

// A single peel of eligible interfaces (Everitt, 2001), with evaluated guides in the spirit
// of Lumen's front-layer translucency (Wright et al., SIGGRAPH 2022, slides 189–190).
PassHandle CaptureFrontLayer(Renderer* renderer, RendererUBO const* globals, RendererResources const& gpu,
                             RendererConfig const& cfg, RendererOutputs& out, ResourceHandle sampler,
                             Span<const RasterDrawQueue> queues, bool shadows)
{
    using enum RHITextureUsageBits;
    auto& front = out.front;
    auto extent = out.extent;
    RHIExtent3D size{extent.x, extent.y, 1};
    auto depth = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth);
    auto opaque = out.depth;
    bool full = cfg.frontLayer == RasterFrontLayer::Full;
    // Off + cheaper back layers keeps the winning fragment in forward. Only its depth is needed.
    bool depthOnly = cfg.frontLayer == RasterFrontLayer::Off;
    if (full || depthOnly) CreateCounters(renderer, front, cfg.frontStatistics);
    History history;
    auto guide = [&](const char* label, RHIResourceFormat format, TemporalResourceHandle* temporal = nullptr)
    {
        RHITextureDesc desc{.usage = SampledImage | TransferSource, .extent = size, .format = format};
        if (format == D32SignedFloat)
            desc.usage |= TransferDestination | DepthStencil;
        else
            desc.usage |= RenderTarget;
        if (!full || !temporal) return renderer->CreateResource(label, desc);
        *temporal = renderer->CreateTemporalResource(label, desc);
        return temporal->Current();
    };
    front.depth = guide("Front depth", D32SignedFloat, &history.depth);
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

    if (!depthOnly)
    {
        front.instance = guide("Front instance + 1", R32Uint, &history.instance);
        front.primitive = guide("Front primitive", R32Uint, &history.primitive);
        front.baseRoughness = guide("Front base and roughness", R16G16B16A16SignedFloat);
        front.normalMetallicTransmission = guide("Front normal, metallic and transmission", R16G16B16A16SignedFloat, &history.normal);
        front.iorCoverage = guide("Front IOR and coverage", R16G16SignedFloat);
    }
    PassHandle captured = kInvalidHandle;
    auto load = RHIAttachmentLoadOp::Clear;
    for (auto queue : queues)
    {
        bool tx = queue.id == RasterQueue::Transmission;
        captured = renderer->CreatePass(tx ? "Front transmission" : "Front transparency", kGraphics, 0u,
            [=](PassHandle p, Renderer* r)
            {
                queue.Bind(r, p, gpu, out.globalUBO);
                r->BindShader(p, RHIShaderStageBits::Fragment, "fragMain", r->GetApplication()->ResolveRelativePathBase(
                    depthOnly ? "Data/Shaders/ETransparency_Depth.spv" :
                    tx ? "Data/Shaders/ETransparency_Front_Transmission.spv" : "Data/Shaders/ETransparency_Front_Transparency.spv"));
                r->BindTextureSampler(p, sampler, "materialSampler");
                r->BindDescriptorSetRead(p, "gTextures2D", gpu.textures2D->GetDescriptorSetLayout());
                if (!depthOnly)
                {
                    r->BindTextureRTV(p, front.instance, Color(R32Uint));
                    r->BindTextureRTV(p, front.primitive, Color(R32Uint));
                    r->BindTextureRTV(p, front.baseRoughness, Color(R16G16B16A16SignedFloat));
                    r->BindTextureRTV(p, front.normalMetallicTransmission, Color(R16G16B16A16SignedFloat));
                    r->BindTextureRTV(p, front.iorCoverage, Color(R16G16SignedFloat));
                }
                r->BindTextureDSV(p, front.depth, {.format = D32SignedFloat, .range = depth});
                r->PassSetRasterizerFlags(p, {.cullMode = RHIPipelineState::PipelineStateDesc::Rasterizer::CullNone}, {});
            },
            [=](PassHandle p, Renderer* r, RHICommandList* cmd)
            {
                if (depthOnly)
                    r->CmdBeginGraphics(p, cmd, extent, {}, {RHIAttachmentLoadOp::Load});
                else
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

    if (depthOnly) return captured;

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

    if (full)
    {
        // A mixed peel still needs the RT shader for blended receivers.
        bool trace = shadows && (cfg.transmissionShadows || std::ranges::any_of(queues, [](auto const& q)
        {
            return q.id == RasterQueue::Transparency;
        }));
        return LightFront(renderer, globals, gpu, out, sampler, history, trace, cfg.frontStatistics,
                          cfg.transmissionShadows);
    }
    if (cfg.frontLayer != RasterFrontLayer::Match) return ready;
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
