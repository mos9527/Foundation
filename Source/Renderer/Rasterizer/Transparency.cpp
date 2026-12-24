#include "Transparency.hpp"
#include <algorithm>
#include <cmath>
#include <numeric>

namespace
{
    constexpr auto kCS = RHIShaderStageBits::Compute;
    constexpr auto kCompute = RHIPipelineStageBits::ComputeShader;
    constexpr auto kGraphics = RHIShaderStageBits::Vertex | RHIShaderStageBits::Fragment;
    constexpr auto kPixel = RHIPipelineStageBits::FragmentShader;
    constexpr auto kLayerFormat = RHIResourceFormat::R16G16B16A16SignedFloat;
    constexpr uint32_t kBins = 512;
    using Warp = Array<uint32_t, kBins + 1>;
    struct Draw
    {
        FroxelGrid grid, fog;
        uint32_t instance, display, capacity, gridShading;
    };
    static_assert(sizeof(Draw) == 80);

    float Depth(RendererUBO const& camera, GSInstance const& i, GPUScene::BlendDraw const& draw)
    {
        float3 center = i.transform + i.rotation * (i.scale * draw.center);
        return -(camera.view * float4(center, 1)).z;
    }

    // Conservative projection of the oriented bounds onto the view axis.
    // Count each covered interval once even where transparent objects overlap.
    Warp MakeWarp(GPUScene const& scene, RendererUBO const& camera, FroxelGrid grid, bool adaptive)
    {
        Warp prefix{};
        if (adaptive)
        {
            const bool ortho = camera.cameraProjection == uint32_t(CameraProjection::Orthographic);
            const float start = ortho ? camera.zNear : 0.f;
            auto bin = [&](float z)
            {
                float u = ortho ? (z - start) / grid.range : std::log1p(std::max(z, 0.f)) / std::log1p(grid.range);
                return std::min(kBins - 1, uint32_t(kBins * std::clamp(u, 0.f, 1.f)));
            };
            Array<int, kBins + 1> change{};
            const float3 axis{camera.view[0].z, camera.view[1].z, camera.view[2].z};
            for (auto const& draw : scene.GetBlendDraws())
            {
                auto i = scene.GetInstance(draw.instanceIndex);
                float center = Depth(camera, i, draw);
                float extent = dot(abs((inverse(i.rotation) * axis) * i.scale), draw.extent);
                if (center + extent < start || center - extent > start + grid.range)
                    continue;
                ++change[bin(center - extent)];
                --change[bin(center + extent) + 1];
            }
            int count = 0;
            for (uint32_t j = 0; j < kBins; ++j)
            {
                count += change[j];
                prefix[j + 1] = prefix[j] + uint32_t(count > 0);
            }
        }
        if (prefix.back() == 0)
            std::iota(prefix.begin(), prefix.end(), 0u);
        return prefix;
    }
} // namespace

void BuildTransparency(Renderer* renderer, RendererUBO* globals, RendererResources const& gpu,
                       RendererConfig const& cfg, bool shadows, Froxel::Field fog, ResourceHandle lutSampler,
                       RendererOutputs& out)
{
    auto const input = out;
    bool const av = cfg.transparency == RasterTransparency::AVBOIT;
    bool const hasFog = fog.params.grid.width != 0;
    FroxelGrid grid = av ? Froxel::MakeVisibilityGrid(input.extent, cfg.oitTileSize, cfg.oitSlices, cfg.oitRange) : FroxelGrid{};
    // Reference capture records individual full-resolution fragments.
    bool const reduced = av && cfg.oitGridShading && !cfg.oitCapture;
    const RHIExtent2D gridExtent{grid.width, grid.height};
    const auto shadingExtent = reduced ? gridExtent : input.extent;
    auto sampler = renderer->CreateSampler(MakeTextureSamplerDesc(cfg));
    auto color = RHITextureSubresourceRange::Create();
    RHITextureViewDesc layer{.format = kLayerFormat, .range = color};
    RHITextureViewDesc depth{.format = RHIResourceFormat::D32SignedFloat,
                             .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)};
    RHITextureDesc target{.usage = RHITextureUsageBits::RenderTarget | RHITextureUsageBits::SampledImage,
                          .extent = {shadingExtent.x, shadingExtent.y, 1},
                          .format = kLayerFormat};
    auto d = renderer->CreateResource("Transparent diffuse and weight", target);
    if (cfg.oitCapture)
        target.usage |= RHITextureUsageBits::TransferSource;
    auto s = renderer->CreateResource("Transparent specular and attenuation", target);
    uint32_t capacity = 0;
    ResourceHandle fragments = kInvalidHandle;
    if (auto* capture = cfg.oitCapture)
    {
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
        warp = renderer->CreateResource("AVBOIT depth mapping", RHIBufferDesc{.usage = usage, .size = sizeof(Warp)});
        splatTarget = renderer->CreateResource("AVBOIT splat attachment",
                                               RHITextureDesc{.usage = RHITextureUsageBits::RenderTarget,
                                                              .extent = {grid.width, grid.height, 1},
                                                              .format = RHIResourceFormat::R8Unorm});
        renderer->CreatePass(
            "AVBOIT clear and remap", RHIDeviceQueueType::Graphics, 0u,
            [=](PassHandle p, Renderer* r)
            {
                r->BindBufferCopyDst(p, optical);
                r->BindBufferCopyDst(p, warp);
            },
            [=](PassHandle, Renderer* r, RHICommandList* cmd)
            {
                auto data = MakeWarp(*gpu.scene, *globals, grid, cfg.oitAdaptive);
                cmd->UpdateBuffer(r->DerefResource(warp).Get<RHIBuffer*>(), 0, AsBytes(AsSpan(data)));
                cmd->FillBuffer(r->DerefResource(optical).Get<RHIBuffer*>(), 0u);
            });
    }

    auto drawPass = [=](bool splat)
    {
        const RHIExtent2D extent = splat ? gridExtent : shadingExtent;
        renderer->CreatePass(
            splat    ? "AVBOIT splat"
                : av ? "AVBOIT shading"
                     : "Forward transparency",
            RHIDeviceQueueType::Graphics, 0u,
            [=](PassHandle p, Renderer* r)
            {
                auto shader = r->GetApplication()->ResolveRelativePathBase(
                    splat ? String("Data/Shaders/ETransparency_Splat.spv")
                          : Format("Data/Shaders/ETransparency_{}{}{}{}.spv", int(av), int(hasFog), int(shadows),
                                   capacity ? "_Capture" : reduced ? "_Reduced" : ""));
                r->BindShader(p, RHIShaderStageBits::Vertex, "vertMain", shader);
                r->BindShader(p, RHIShaderStageBits::Fragment, "fragMain", shader);
                r->BindBufferUniform(p, input.globalUBO, RHIPipelineStageBits::AllGraphics, "globalParams");
                auto vertex =
                    shadows && !splat ? RHIPipelineStageBits::AllGraphics : RHIPipelineStageBits::VertexShader;
                r->BindBufferStorageRead(p, gpu.instanceBuffer, vertex, "instances");
                r->BindBufferStorageRead(p, gpu.primitiveBuffer, vertex, "staticPrimitives");
                r->BindBufferStorageRead(p, gpu.dynamicPrimitiveBuffer, vertex, "dynamicPrimitives");
                r->BindBufferStorageRead(p, gpu.materialBuffer, kPixel, "materials");
                r->BindTextureSampler(p, sampler, "materialSampler");
                r->BindDescriptorSetRead(p, "gTextures2D", gpu.textures2D->GetDescriptorSetLayout());
                if (av)
                    r->BindBufferStorageRead(p, warp, kPixel, "depthWarp");
                if (splat || reduced)
                    r->BindTextureSRV(p, input.depth, "sceneDepth", kPixel, depth);
                if (splat)
                {
                    r->BindBufferUnordered(p, optical, kPixel, "opticalDepth");
                    r->BindTextureRTV(p, splatTarget, {.format = RHIResourceFormat::R8Unorm, .range = color});
                }
                else
                {
                    r->BindTextureSampler(p, lutSampler, "gLutSampler");
                    if (!reduced)
                        r->BindTextureDSV(p, input.depth, depth, true);
                    if (capacity)
                        r->BindBufferUnordered(p, fragments, kPixel, "fragments");
                    r->BindBufferStorageRead(p, gpu.lightBuffer, kPixel, "lights");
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
                }
                r->BindPushConstant(p, kGraphics, 0, sizeof(Draw));
                using Raster = RHIPipelineState::PipelineStateDesc::Rasterizer;
                r->PassSetRasterizerFlags(
                    p, {.cullMode = (cfg.cullFlags & CullFlagsBits::Backface) ? Raster::CullBack : Raster::CullNone},
                    {.depthTest = !splat && !reduced, .depthWrite = false});
            },
            [=](PassHandle p, Renderer* r, RHICommandList* cmd)
            {
                if (splat)
                    r->CmdBeginGraphics(p, cmd, extent, {{{RHIAttachmentLoadOp::DontCare}}});
                else
                    r->CmdBeginGraphics(p, cmd, extent,
                                        {{{RHIAttachmentLoadOp::Clear, {}}, {RHIAttachmentLoadOp::Clear, {}}}});
                r->CmdSetPipeline(p, cmd);
                r->CmdBindDescriptorSet(p, cmd, "gTextures2D", gpu.textures2D->GetDescriptorSet());
                cmd->SetViewport(0, 0, extent.x, extent.y, 0, 1, true).SetScissor(0, 0, extent.x, extent.y);
                auto issue = [&](GPUScene::BlendDraw const& item)
                {
                    r->CmdSetPushConstant(p, cmd, kGraphics, 0,
                                          Draw{grid, fog.params.grid, item.instanceIndex, cfg.oitView, capacity, reduced});
                    cmd->Draw(item.indexCount);
                };
                auto draws = gpu.scene->GetBlendDraws();
                if (av)
                {
                    for (auto const& item : draws)
                        issue(item);
                }
                else
                {
                    struct Key
                    {
                        float depth;
                        GPUScene::BlendDraw const* draw;
                    };
                    Vector<Key> keys(GLOBAL_ALLOC);
                    keys.reserve(draws.size());
                    for (auto const& item : draws)
                        keys.push_back({Depth(*globals, gpu.scene->GetInstance(item.instanceIndex), item), &item});
                    std::stable_sort(
                        keys.begin(), keys.end(), [](Key a, Key b)
                        { return a.depth == b.depth ? a.draw->stableID < b.draw->stableID : a.depth > b.depth; });
                    for (auto key : keys)
                        issue(*key.draw);
                }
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

    constexpr auto clamp = RHIDeviceSampler::SamplerDesc::AddressMode::ClampToEdge;
    auto upsample = reduced ? renderer->CreateSampler({.addressMode = {.u = clamp, .v = clamp}}) : kInvalidHandle;
    target.extent = {input.extent.x, input.extent.y, 1};
    target.format = out.aovFormat;
    target.usage |= RHITextureUsageBits::StorageImage | RHITextureUsageBits::TransferSource;
    out.diffuse = renderer->CreateResource("Composite diffuse", target);
    out.specular = renderer->CreateResource("Composite specular", target);
    renderer->CreatePass(
        "Transparency resolve", RHIDeviceQueueType::Graphics, 0u,
        [=](PassHandle p, Renderer* r)
        {
            auto path = reduced ? "Data/Shaders/ECSOITResolve_Reduced.spv" : "Data/Shaders/ECSOITResolve.spv";
            r->BindShader(p, kCS, "main", r->GetApplication()->ResolveRelativePathBase(path));
            if (reduced)
                r->BindTextureSampler(p, upsample, "layerSampler");
            r->BindBufferUniform(p, input.globalUBO, kCompute, "globalParams");
            RHITextureViewDesc hdr{.format = input.aovFormat, .range = color};
            r->BindTextureSRV(p, input.diffuse, "inputDiffuse", kCompute, hdr);
            r->BindTextureSRV(p, input.specular, "inputSpecular", kCompute, hdr);
            r->BindTextureSRV(p, d, "layerDiffuse", kCompute, layer);
            r->BindTextureSRV(p, s, "layerSpecular", kCompute, layer);
            r->BindTextureUAV(p, out.diffuse, "diffuse", kCompute, hdr);
            r->BindTextureUAV(p, out.specular, "specular", kCompute, hdr);
        },
        [=](PassHandle p, Renderer* r, RHICommandList* cmd)
        {
            r->CmdSetPipeline(p, cmd);
            r->CmdDispatch(p, cmd, {input.extent.x, input.extent.y, 1});
        });
}
