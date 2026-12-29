#include "RTScreenLighting.hpp"
#include "../Shaders/RasterParams.h"
#include <Core/Hash.hpp>

namespace
{
    constexpr auto kCompute = RHIPipelineStageBits::ComputeShader;
    constexpr auto kShader = RHIShaderStageBits::Compute;
    constexpr auto kQueue = RHIDeviceQueueType::Graphics;
    constexpr auto kConfidence = RHIResourceFormat::R8G8B8A8Unorm;
    constexpr auto kUint = RHIResourceFormat::R32Uint;

    RHITextureDesc Texture(RHIExtent2D size, RHIResourceFormat format = kRasterSignalFormat, uint32_t layers = 1)
    {
        return {.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage |
                         RHITextureUsageBits::TransferSource,
                .extent = {size.x, size.y, 1}, .format = format, .arrayLayers = layers};
    }

    RHITextureViewDesc View(RHIResourceFormat format = kRasterSignalFormat, uint32_t layers = 0)
    {
        if (!layers) return {.format = format, .range = RHITextureSubresourceRange::Create()};
        return {.format = format, .dimension = RHITextureDimension::E2DArray,
                .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color, 0, 1, 0, layers)};
    }

    void Dispatch(Renderer* r, PassHandle pass, RHICommandList* cmd, RasterDirectSettings settings, RHIExtent2D size)
    {
        r->CmdSetPipeline(pass, cmd);
        r->CmdSetPushConstant(pass, cmd, kShader, 0, settings);
        r->CmdDispatch(pass, cmd, {size.x, size.y, 1});
    }
} // namespace

RasterDirectOutput ReconstructRasterDirect(RasterFeatureContext const& ctx, RendererResources const& gpu,
                                           RasterDirectSamples samples, ResourceHandle motion,
                                           ResourceHandle lutSampler, bool screenGI)
{
    auto* r = ctx.renderer;
    auto* textures = ctx.gpu->GetTexture2DPool();
    auto const& cfg = *ctx.cfg;
    const auto grid = samples.extent;
    const auto size = ctx.extent;
    const bool temporal = cfg.rasterDenoiseTemporal;
    const auto* channel = cfg.rasterDirectDebug;
    RasterDirectSettings settings{grid.x, grid.y, 0, cfg.rasterDirectSpatial, cfg.rasterDirectConfidence, 0};

    auto bind = [=](PassHandle pass, Renderer* renderer, const char* shader)
    {
        renderer->BindShader(pass, kShader, "main", renderer->GetApplication()->ResolveRelativePathBase(shader));
        renderer->BindPushConstant(pass, kShader, 0, sizeof(RasterDirectSettings));
        renderer->BindBufferUniform(pass, ctx.globalUBO, kCompute, "globalParams");
        renderer->BindTextureSRV(pass, ctx.depth, "depth", kCompute,
            {.format = RHIResourceFormat::D32SignedFloat,
             .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
        renderer->BindTextureSRV(pass, ctx.instanceID, "instanceID", kCompute, View(kUint));
        renderer->BindTextureSRV(pass, ctx.gbuffer0, "RT0", kCompute, View(RHIResourceFormat::R8G8B8A8Unorm));
        renderer->BindTextureSRV(pass, ctx.gbuffer1, "RT1", kCompute, View(RHIResourceFormat::A2B10G10R10Unorm));
    };

    auto desc = Texture(grid);
    auto d = r->CreateTemporalResource("Direct temporal diffuse and age", desc);
    auto s = r->CreateTemporalResource("Direct temporal specular and age", desc);
    auto moments = r->CreateTemporalResource("Direct raw luminance moments", desc);
    auto surface = r->CreateTemporalResource("Direct receiver history", Texture(grid, kUint, 3));
    auto confidence = r->CreateResource("Direct shading and history confidence", Texture(grid, kConfidence));
    auto signal = View();
    // Keep temporal on the RT direct queue to avoid competing with async Hi-Z and GTAO.
    r->CreatePass("DIRECT temporal reconstruction", RHIDeviceQueueType::Compute, 0,
        [=](PassHandle p, Renderer* g)
        {
            bind(p, g, "Data/Shaders/ECSDirectTemporal.spv");
            g->BindBufferStorageRead(p, ctx.instanceBuffer, kCompute, "instances");
            g->BindBufferStorageRead(p, gpu.previousPoseBuffer, kCompute, "previousPoses");
            g->BindTextureSRV(p, motion, "motion", kCompute, View(RHIResourceFormat::R16G16SignedFloat));
            g->BindTextureSRV(p, samples.observedDiffuse, "observedDiffuse", kCompute, signal);
            g->BindTextureSRV(p, samples.observedSpecular, "observedSpecular", kCompute, signal);
            g->BindTextureSRV(p, d.Previous(), "prevDiffuse", kCompute, signal);
            g->BindTextureSRV(p, s.Previous(), "prevSpecular", kCompute, signal);
            g->BindTextureSRV(p, moments.Previous(), "prevMoments", kCompute, signal);
            g->BindTextureSRV(p, surface.Previous(), "prevSurface", kCompute, View(kUint, 3));
            g->BindTextureUAV(p, d.Current(), "nextDiffuse", kCompute, signal);
            g->BindTextureUAV(p, s.Current(), "nextSpecular", kCompute, signal);
            g->BindTextureUAV(p, moments.Current(), "nextMoments", kCompute, signal);
            g->BindTextureUAV(p, surface.Current(), "nextSurface", kCompute, View(kUint, 3));
            g->BindTextureUAV(p, confidence, "confidenceOut", kCompute, View(kConfidence));
        },
        [=, frame = UINT64_MAX, previous = UINT32_MAX, key = uint64_t{}, sun = float3(0)]
        (PassHandle p, Renderer* g, RHICommandList* cmd) mutable
        {
            auto const& u = *ctx.globals;
            auto sceneKey = ctx.gpu->GetReprojectionHistoryKey(GPUScene::HistoryDomain::RasterLighting);
            auto next = Core::FNV1a64(sceneKey, u.ptDenoiseHistoryEpoch,
                u.cameraProjection, u.zNear, u.cameraTanHalfFov.x, u.cameraTanHalfFov.y, u.proj[2][2], u.proj[3][2],
                u.dbgMaterialFlags, u.rasterRTShadowBias, u.neeATCandidates);
            bool valid = temporal && frame != UINT64_MAX && frame + 1 == g->GetFrame() &&
                previous + 1 == u.frameNumber && next == key && g->IsPreviousValid(surface) &&
                g->IsPreviousValid(d) && g->IsPreviousValid(s) && g->IsPreviousValid(moments);
            auto limit = ctx.gpu->UpdateSunHistoryLimit(sun);
            settings.historyLimit = valid ? limit : 0;
            frame = g->GetFrame();
            previous = u.frameNumber;
            key = next;
            Dispatch(g, p, cmd, settings, grid);
        });

    auto bindTemporal = [=](PassHandle p, Renderer* g)
    {
        g->BindTextureSRV(p, d.Current(), "temporalD", kCompute, signal);
        g->BindTextureSRV(p, s.Current(), "temporalS", kCompute, signal);
        g->BindTextureSRV(p, moments.Current(), "moments", kCompute, signal);
        g->BindTextureSRV(p, confidence, "confidence", kCompute, View(kConfidence));
    };
    auto diff = r->CreateResource("Direct filtered diffuse", desc);
    auto spec = r->CreateResource("Direct filtered specular", desc);
    r->CreatePass("DIRECT spatial reconstruction", kQueue, 0,
        [=](PassHandle p, Renderer* g)
        {
            bind(p, g, "Data/Shaders/ECSDirectSpatial.spv");
            bindTemporal(p, g);
            g->BindTextureUAV(p, diff, "filteredD", kCompute, signal);
            g->BindTextureUAV(p, spec, "filteredS", kCompute, signal);
        },
        [=](PassHandle p, Renderer* g, RHICommandList* cmd) { Dispatch(g, p, cmd, settings, grid); });

    // Screen-space hits and diagnostics sample the reconstructed pair independently.
    if (!screenGI && !channel)
        return {.diffuse = diff, .specular = spec, .needsUpsample = true};

    RasterDirectOutput result{r->CreateResource("Direct diffuse radiance", Texture(size)),
                              r->CreateResource("Direct specular radiance", Texture(size))};
    auto bindMaterial = [=](PassHandle p, Renderer* g)
    {
        g->BindTextureSampler(p, lutSampler, "gLutSampler");
        g->BindDescriptorSetRead(p, "gTextures2D", textures->GetDescriptorSetLayout());
    };
    auto publish = [=](PassHandle p, Renderer* g, RHICommandList* cmd)
    {
        g->CmdSetPipeline(p, cmd);
        g->CmdBindDescriptorSet(p, cmd, "gTextures2D", textures->GetDescriptorSet());
        auto params = settings;
        if (channel) params.channel = *channel;
        g->CmdSetPushConstant(p, cmd, kShader, 0, params);
        g->CmdDispatch(p, cmd, {size.x, size.y, 1});
    };
    r->CreatePass("DIRECT upsample", kQueue, 0,
        [=](PassHandle p, Renderer* g)
        {
            bind(p, g, "Data/Shaders/ECSDirectPublish.spv");
            bindMaterial(p, g);
            g->BindTextureSRV(p, ctx.screenHiZ, "screenHiZ", kCompute, View(RHIResourceFormat::R32SignedFloat));
            g->BindTextureSRV(p, diff, "filteredD", kCompute, signal);
            g->BindTextureSRV(p, spec, "filteredS", kCompute, signal);
            g->BindTextureUAV(p, result.diffuse, "radianceD", kCompute, View());
            g->BindTextureUAV(p, result.specular, "radianceS", kCompute, View());
        }, [publish](PassHandle p, Renderer* g, RHICommandList* cmd) { publish(p, g, cmd); });
    if (channel)
    {
        result.debug = r->CreateResource("DIRECT diagnostic", Texture(size));
        r->CreatePass("DIRECT debug view", kQueue, 0,
            [=](PassHandle p, Renderer* g)
            {
                bind(p, g, "Data/Shaders/ECSDirectDebug.spv");
                bindMaterial(p, g);
                bindTemporal(p, g);
                g->BindTextureSRV(p, surface.Current(), "receiver", kCompute, View(kUint, 3));
                g->BindTextureSRV(p, samples.observedDiffuse, "observedDiffuse", kCompute, signal);
                g->BindTextureSRV(p, samples.diffuse, "rawD", kCompute, View());
                g->BindTextureSRV(p, samples.specular, "rawS", kCompute, View());
                g->BindTextureSRV(p, result.diffuse, "radianceD", kCompute, View());
                g->BindTextureSRV(p, result.specular, "radianceS", kCompute, View());
                g->BindTextureUAV(p, result.debug, "diagnostic", kCompute, View());
            }, [publish](PassHandle p, Renderer* g, RHICommandList* cmd) { publish(p, g, cmd); });
    }
    return result;
}
