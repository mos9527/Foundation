#include "Grid.hpp"
#include <Core/Hash.hpp>
#include <algorithm>
#include <cmath>

namespace Froxel
{
    constexpr auto kFormat = RHIResourceFormat::R16G16B16A16SignedFloat;
    constexpr auto kCompute = RHIPipelineStageBits::ComputeShader;
    constexpr auto kCS = RHIShaderStageBits::Compute;

    FroxelGrid MakeVisibilityGrid(RHIExtent2D extent, uint32_t tileSize, uint32_t slices, float range)
    {
        CHECK(extent.x && extent.y);
        tileSize = std::clamp(tileSize, 4u, 128u);
        slices = std::clamp(slices, 1u, 256u);
        range = std::isfinite(range) ? std::clamp(range, .01f, 1e5f) : 48.f;
        tileSize = std::max(tileSize, 1 + (std::max(extent.x, extent.y) - 1) / 256);
        for (;; ++tileSize)
        {
            auto x = 1 + (extent.x - 1) / tileSize, y = 1 + (extent.y - 1) / tileSize;
            if (x * y * slices <= 8u * 1024 * 1024)
                return {x, y, slices, range, 0, 0, slices / std::log2(1 + range), 1};
        }
    }

    static RHITextureDesc VolumeDesc(FroxelGrid grid)
    {
        return {.dimension = RHITextureDimension::E3D,
                .usage = RHITextureUsageBits::SampledImage | RHITextureUsageBits::StorageImage |
                    RHITextureUsageBits::TransferSource,
                .extent = {grid.width, grid.height, grid.slices},
                .format = kFormat};
    }

    static RHITextureDesc SliceDesc(FroxelGrid grid, bool enabled)
    {
        return {.usage = RHITextureUsageBits::SampledImage | RHITextureUsageBits::StorageImage,
                .extent = {enabled ? grid.width : 1u, enabled ? grid.height : 1u, 1},
                .format = RHIResourceFormat::R32SignedFloat};
    }

    Layout FogLayout(RHIDevice const& device, RHIExtent2D extent, FroxelSettings const& cfg, bool realtime)
    {
        const uint32_t limit = device.GetCapabilities().maxImageDimension3D;
        CHECK(extent.x && extent.y && limit);
        const uint64_t budget = uint64_t(std::clamp(cfg.budgetMiB, 16u, 2048u)) << 20;
        const uint32_t fields = cfg.FieldCount(realtime);
        const uint32_t slices = std::clamp(cfg.slices, 1u, limit);
        float range = std::isfinite(cfg.range) ? std::clamp(cfg.range, .01f, 1e5f) : 48.f;
        float start = std::isfinite(cfg.startDistance)
            ? std::clamp(cfg.startDistance, 0.f, FroxelSettings::MaxStart(range)) : 0.f;
        float scale = std::isfinite(cfg.depthDistributionScale) ? cfg.depthDistributionScale : 32.f;
        scale = std::max(FroxelSettings::MinDepthScale(slices), std::min(scale, 1024.f));
        float factor = float((std::exp2(double(slices) / scale) - 1) / (range - start));
        uint32_t tile = std::max(std::clamp(cfg.tileSize, 4u, 128u), 1 + (std::max(extent.x, extent.y) - 1) / limit);
        uint64_t placeholders = 0;
        if (!cfg.UseHistory())
            placeholders = device.GetMemoryRequirements(VolumeDesc({1, 1, 1})).size * (cfg.UseGather(realtime) ? 4 : 2);
        // Count the actual image requirements, including tiling and both history slots, before graph aliasing.
        for (;; ++tile)
        {
            FroxelGrid grid{1 + (extent.x - 1) / tile, 1 + (extent.y - 1) / tile,
                            slices, range, start, cfg.cubic, scale, factor};
            uint64_t cells = uint64_t(grid.width) * grid.height * slices;
            if (cells * fields * 8 <= budget)
            {
                uint64_t bytes = fields * device.GetMemoryRequirements(VolumeDesc(grid)).size +
                    2 * device.GetMemoryRequirements(SliceDesc(grid, cfg.UseDepthCull())).size + placeholders;
                if (bytes <= budget)
                    return {grid, tile, bytes};
            }
            CHECK_MSG(grid.width > 1 || grid.height > 1, "Froxel column exceeds the view's memory budget");
        }
    }

    RHITextureViewDesc View()
    {
        return {
            .format = kFormat, .dimension = RHITextureDimension::E3D, .range = RHITextureSubresourceRange::Create()};
    }

    static RHITextureViewDesc SliceView()
    {
        return {.format = RHIResourceFormat::R32SignedFloat, .range = RHITextureSubresourceRange::Create()};
    }

    Field Allocate(Renderer* r, RendererOutputs const& input, FroxelSettings const& cfg, DepthPyramid hiz)
    {
        const bool realtime = input.kind == RendererKind::Realtime;
        const auto grid = FogLayout(*r->GetDevice(), input.extent, cfg, realtime).grid;
        auto desc = VolumeDesc(grid);
        constexpr auto clamp = RHIDeviceSampler::SamplerDesc::AddressMode::ClampToEdge;
        auto sampler = r->CreateSampler({.addressMode = {.u = clamp, .v = clamp, .w = clamp}});
        bool shared = cfg.UseHistory() && !cfg.UseGather(realtime);
        auto cells = shared ? kInvalidHandle : r->CreateResource("Froxel source and extinction", desc);
        auto integral = r->CreateResource("Froxel radiance and transmittance", desc);
        if (!cfg.UseHistory())
            desc.extent = {1, 1, 1}; // Inactive descriptors only.
        auto lighting = r->CreateTemporalResource(shared ? "Froxel source and extinction" : "Froxel direct history", desc);
        auto gather = cfg.UseGather(realtime) ? r->CreateTemporalResource("Froxel gather history", desc) : TemporalResourceHandle{};
        auto visible = r->CreateTemporalResource("Froxel visible slices", SliceDesc(grid, cfg.UseDepthCull()));
        if (cfg.UseDepthCull())
        {
            bool pyramid = hiz.texture != kInvalidHandle;
            r->CreatePass(
                pyramid ? "Froxel depth from Hi-Z" : "Froxel depth reduction", RHIDeviceQueueType::Graphics, 0,
                [=](PassHandle p, Renderer* g)
                {
                    g->BindShader(p, kCS, pyramid ? "fromHiZ" : "fromDepth",
                                  g->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSFroxelDepth.spv"));
                    g->BindBufferUniform(p, input.globalUBO, kCompute, "globalParams");
                    if (pyramid)
                        g->BindTextureSRV(p, hiz.texture, "sourceDepth", kCompute,
                            {.format = RHIResourceFormat::R32SignedFloat,
                             .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color, 0, hiz.levels)});
                    else
                        g->BindTextureSRV(p, input.depth, "sourceDepth", kCompute,
                            {.format = RHIResourceFormat::D32SignedFloat,
                             .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
                    g->BindTextureSampler(p, pyramid ? hiz.sampler : sampler, "depthSampler");
                    g->BindTextureUAV(p, visible.Current(), "sliceLimit", kCompute, SliceView());
                    g->BindPushConstant(p, kCS, 0, sizeof(grid));
                },
                [=](PassHandle p, Renderer* g, RHICommandList* cmd)
                {
                    g->CmdSetPipeline(p, cmd);
                    g->CmdSetPushConstant(p, cmd, kCS, 0, grid);
                    if (pyramid)
                        g->CmdDispatch(p, cmd, {grid.width, grid.height, 1});
                    else
                        cmd->Dispatch(grid.width, grid.height, 1);
                });
        }
        return {{grid, cfg.display, std::min(grid.slices - 1, cfg.slice), cfg.slab, cfg.lighting, cfg.UseDepthCull()},
                shared ? lighting.Current() : cells, integral, sampler, lighting, gather, visible};
    }

    void BindLighting(Renderer* r, PassHandle p, Field const& field)
    {
        r->BindTextureSRV(p, field.visibleSlices.Current(), "visibleSlices", kCompute, SliceView());
        r->BindTextureSRV(p, field.visibleSlices.Previous(), "previousVisibleSlices", kCompute, SliceView());
        r->BindTextureSRV(p, field.lighting.Previous(), "previousLighting", kCompute, View());
        r->BindTextureUAV(p, field.cells, "fogCells", kCompute, View());
        r->BindPushConstant(p, kCS, 0, sizeof(FroxelLightingPush));
    }

    static float Halton(uint32_t index, uint32_t base)
    {
        float value = 0, weight = 1;
        for (; index; index /= base)
        {
            weight /= base;
            value += weight * (index % base);
        }
        return value;
    }

    FroxelLightingPush History::Advance(Renderer& renderer, Field const& field, RendererConfig const& config,
                                        RendererUBO const& view, GPUScene const& scene)
    {
        auto const& settings = config.froxel;
        FroxelLightingPush push{field.params};
        if (!settings.UseHistory())
        {
            push.jitter[0] = float3(.5f);
            return push;
        }

        push.missSamples = std::clamp(settings.historyMissSamples, 1u, uint32_t(std::size(push.jitter)));
        for (uint32_t i = 0; i < push.missSamples; ++i)
        {
            uint32_t index = ((view.frameNumber + 3 - i) & 1023) + 1;
            push.jitter[i] = {Halton(index, 2), Halton(index, 3), Halton(index, 5)};
        }

        auto const sceneKey = scene.GetReprojectionHistoryKey(GPUScene::HistoryDomain::Froxel);
        auto const nextKey = Core::FNV1a64(sceneKey, view.ptDenoiseHistoryEpoch, view.cameraProjection, view.zNear,
                                           view.proj[2][2], view.proj[3][2], view.fogShadowSteps);
        float3 direction = -float3(view.inverseView[2]);
        bool valid = renderer.IsPreviousValid(field.lighting) &&
            (!field.gather.IsValid() || renderer.IsPreviousValid(field.gather)) &&
            (!field.params.depthCull || renderer.IsPreviousValid(field.visibleSlices)) &&
            nextKey == key && view.frameNumber == frame + 1 &&
            (view.cameraProjection != uint32_t(CameraProjection::Orthographic) || dot(direction, cameraDirection) > .97f);
        float3 nextSun{};
        if (scene.GetLightCount() > 1)
        {
            auto light = scene.GetLight(1);
            if ((light.flags & kGSLightTypeMask) == kGSLightTypeDirectional)
                nextSun = light.direction;
        }
        // Fade history over a 0.01 radian sun movement instead of resetting on every animation tick.
        float confidence = std::max(0.f, 1 - 100 * length(nextSun - sun));
        if (valid && confidence > 0)
        {
            bool paused = config.ptRenderPaused && *config.ptRenderPaused;
            float weight = std::min(settings.historyWeight, float(samples) / (samples + 1));
            push.historyWeight = paused ? 1.f : confidence * weight;
        }
        if (push.historyWeight < 1)
            samples = push.historyWeight > 0 ? std::min(64u, samples + 1) : push.missSamples;
        frame = view.frameNumber;
        key = nextKey;
        sun = nextSun;
        cameraDirection = direction;
        return push;
    }

    void Integrate(Renderer* renderer, ResourceHandle globals, Field field)
    {
        renderer->CreatePass(
            "Froxel integration", RHIDeviceQueueType::Graphics, 0,
            [=](PassHandle p, Renderer* r)
            {
                r->BindShader(p, kCS, "main",
                              r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSFroxelIntegrate.spv"));
                r->BindBufferUniform(p, globals, kCompute, "globalParams");
                r->BindTextureSRV(p, field.cells, "fogCells", kCompute, View());
                r->BindTextureSRV(p, field.visibleSlices.Current(), "visibleSlices", kCompute, SliceView());
                r->BindTextureUAV(p, field.integral, "fogIntegral", kCompute, View());
                r->BindPushConstant(p, kCS, 0, sizeof(FroxelPush));
            },
            [=](PassHandle p, Renderer* r, RHICommandList* cmd)
            {
                r->CmdSetPipeline(p, cmd);
                r->CmdSetPushConstant(p, cmd, kCS, 0, field.params);
                r->CmdDispatch(p, cmd, {field.params.grid.width, field.params.grid.height, 1});
            });
    }

    void BindField(Renderer* r, PassHandle p, Field field, RHIPipelineStage stage)
    {
        r->BindTextureSRV(p, field.integral, "fogIntegral", stage, View());
        r->BindTextureSampler(p, field.sampler, "gridSampler");
    }

    void Composite(Renderer* renderer, RendererOutputs const& input, RendererOutputs& output, Field field)
    {
        output.fogGrid = field.params.grid;
        output.fogCells = field.cells;
        output.fogIntegral = field.integral;
        renderer->CreatePass(
            "Froxel composite", RHIDeviceQueueType::Graphics, 0,
            [=](PassHandle p, Renderer* r)
            {
                r->BindShader(p, kCS, "main",
                              r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSFroxelComposite.spv"));
                BindField(r, p, field, kCompute);
                r->BindTextureSRV(p, field.cells, "fogCells", kCompute, View());
                r->BindBufferUniform(p, input.globalUBO, kCompute, "globalParams");
                r->BindTextureSRV(p, input.depth, "sceneDepth", kCompute,
                                  {.format = RHIResourceFormat::D32SignedFloat,
                                   .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
                RHITextureViewDesc color{.format = input.aovFormat, .range = RHITextureSubresourceRange::Create()};
                r->BindTextureSRV(p, input.diffuse, "inputDiffuse", kCompute, color);
                r->BindTextureSRV(p, input.specular, "inputSpecular", kCompute, color);
                r->BindTextureUAV(p, output.diffuse, "diffuse", kCompute, color);
                r->BindTextureUAV(p, output.specular, "specular", kCompute, color);
                r->BindPushConstant(p, kCS, 0, sizeof(FroxelPush));
            },
            [=](PassHandle p, Renderer* r, RHICommandList* cmd)
            {
                r->CmdSetPipeline(p, cmd);
                r->CmdSetPushConstant(p, cmd, kCS, 0, field.params);
                r->CmdDispatch(p, cmd, {input.extent.x, input.extent.y, 1});
            });
    }
} // namespace Froxel
