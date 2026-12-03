#include "RTScreenLighting.hpp"
#include <algorithm>
#include "../Relax.hpp"

namespace
{
    constexpr auto kCompute = RHIPipelineStageBits::ComputeShader;
    constexpr auto kFormat = RHIResourceFormat::R16G16B16A16SignedFloat;
    struct RasterDiffuseSettings
    {
        uint32_t samples;
        float maxDistance, originBias, depthTolerance, screenFade, strength;
    };
    static_assert(sizeof(RasterDiffuseSettings) == 24);

    struct RasterScreenSettings
    {
        uint32_t diffuseEnabled, specularEnabled, directEnabled;
        float specularStrength;
        float maxRoughness, maxDistance, originBias, depthTolerance, screenFade;
        RasterDiffuseSettings diffuse;
    };
    static_assert(sizeof(RasterScreenSettings) == 60);

    RasterDiffuseSettings MakeRasterDiffuseSettings(RendererConfig const& cfg)
    {
        return {.samples = std::clamp(cfg.rasterIndirectSamples, 1u, 8u),
                .maxDistance = std::max(cfg.rasterIndirectMaxDistance, 1e-3f),
                .originBias = std::max(cfg.rasterIndirectOriginBias, 0.0f),
                .depthTolerance = std::clamp(cfg.rasterIndirectDepthTolerance, 0.0f, 0.1f),
                .screenFade = std::clamp(cfg.rasterIndirectScreenFade, 0.0f, 0.5f),
                .strength = std::clamp(cfg.rasterIndirectStrength, 0.0f, 1.0f)};
    }

    void BindRasterDiffuseSurface(RasterFeatureContext const& ctx, PassHandle pass, Renderer* renderer)
    {
        RHITextureViewDesc const color{.format = kFormat, .range = RHITextureSubresourceRange::Create()};
        renderer->BindBufferUniform(pass, ctx.globalUBO.Current(), kCompute, "globalParams");
        renderer->BindBufferStorageRead(pass, ctx.lightBuffer, kCompute, "lights");
        renderer->BindTextureSRV(
            pass, ctx.gbuffer0, "RT0", kCompute,
            {.format = RHIResourceFormat::R8G8B8A8Unorm, .range = RHITextureSubresourceRange::Create()});
        renderer->BindTextureSRV(
            pass, ctx.gbuffer1.Current(), "RT1", kCompute,
            {.format = RHIResourceFormat::A2B10G10R10Unorm, .range = RHITextureSubresourceRange::Create()});
        renderer->BindTextureSRV(pass, ctx.depth.Current(), "depth", kCompute,
                                 {.format = RHIResourceFormat::D32SignedFloat,
                                  .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
        renderer->BindTextureSRV(
            pass, ctx.ambientOcclusion, "ambientOcclusion", kCompute,
            {.format = RHIResourceFormat::R16Unorm, .range = RHITextureSubresourceRange::Create()});
        renderer->BindTextureSRV(pass, ctx.diffuse, "baseDiffuse", kCompute, color);
    }

    void BindRasterScreenTraceScene(RasterFeatureContext const& ctx, PassHandle pass, Renderer* renderer,
                                    ResourceHandle materialSampler)
    {
        renderer->BindAccelerationStructureSRV(pass, ctx.tlas, kCompute, "scene");
        renderer->BindTextureSRV(
            pass, ctx.screenHiZ.Current(), "screenHiZ", kCompute,
            {.format = RHIResourceFormat::R32SignedFloat, .range = RHITextureSubresourceRange::Create()});
        renderer->BindBufferStorageRead(pass, ctx.instanceBuffer, kCompute, "instances");
        renderer->BindBufferStorageRead(pass, ctx.materialBuffer, kCompute, "materials");
        renderer->BindBufferStorageRead(pass, ctx.primitiveBuffer, kCompute, "staticPrimitives");
        renderer->BindBufferStorageRead(pass, ctx.dynamicPrimitiveBuffer, kCompute, "dynamicPrimitives");
        renderer->BindTextureSRV(pass, ctx.instanceID, "instanceID", kCompute,
                                 {.format = RHIResourceFormat::R32Uint, .range = RHITextureSubresourceRange::Create()});
        renderer->BindTextureSampler(pass, materialSampler, "materialSampler");
    }
} // namespace

void BuildRasterRTScreenLighting(RasterFeatureContext& ctx, ResourceHandle environmentSpecular,
                                 RasterDirectSamples direct, bool diffuseEnabled, bool specularEnabled,
                                 ResourceHandle motionVectors, ResourceHandle lutSampler)
{
    auto* r = ctx.renderer;
    auto* textures = ctx.gpu->GetTexture2DPool();
    const bool halfRes = ctx.cfg->rasterHalfResolutionTraces && (diffuseEnabled || specularEnabled);
    const uint32_t step = halfRes ? 2u : 1u;
    const RHIExtent2D traceExtent{(ctx.extent.x + step - 1) / step, (ctx.extent.y + step - 1) / step};
    auto create = [&](StringView name, RHIResourceFormat format, RHIExtent2D extent, RHITextureUsage extra = {})
    {
        return r->CreateResource(
            name,
            RHITextureDesc{.usage = RHITextureUsageBits::SampledImage | RHITextureUsageBits::StorageImage | extra,
                           .extent = {extent.x, extent.y, 1},
                           .format = format});
    };
    RHITextureViewDesc const color{.format = kFormat, .range = RHITextureSubresourceRange::Create()};
    const bool denoise = motionVectors != kInvalidHandle;
    constexpr auto motionFormat = RHIResourceFormat::R16G16SignedFloat;
    RelaxGuides guides;
    RendererOutputs signals{};
    signals.extent = traceExtent;
    if (denoise)
    {
        guides.normalRoughness = create("Raster RELAX normal and roughness", kRelaxNormalFormat, traceExtent);
        guides.linearDepth = create("Raster RELAX view depth", kRelaxDepthFormat, traceExtent);
        guides.pixelStep = {step, step};
        signals.motionVectors = halfRes ? create("Raster RELAX motion", motionFormat, traceExtent) : motionVectors;
    }
    signals.aovFormat = kFormat;
    signals.diffuse = create("Raster diffuse radiance and hit distance", kFormat, traceExtent);
    signals.specular = create("Raster glossy radiance and hit distance", kFormat, traceExtent);
    auto materialSampler = r->CreateSampler(MakeTextureSamplerDesc(*ctx.cfg));
    using Address = RHIDeviceSampler::SamplerDesc::AddressMode;
    auto environmentSampler =
        r->CreateSampler({.addressMode = {Address::Repeat, Address::ClampToEdge, Address::ClampToEdge}});
    auto bindSurface = [=](PassHandle pass, Renderer* renderer)
    {
        BindRasterDiffuseSurface(ctx, pass, renderer);
        renderer->BindTextureSampler(pass, lutSampler, "gLutSampler");
        renderer->BindDescriptorSetRead(pass, "gTextures2D", textures->GetDescriptorSetLayout());
        renderer->BindTextureSRV(pass, ctx.specular, "baseSpecular", kCompute, color);
        renderer->BindTextureSRV(pass, direct.diffuse != kInvalidHandle ? direct.diffuse : ctx.diffuse,
                                 "sampledDirectDiffuse", kCompute, color);
        renderer->BindTextureSRV(pass, direct.specular != kInvalidHandle ? direct.specular : ctx.specular,
                                 "sampledDirectSpecular", kCompute, color);
        renderer->BindPushConstant(pass, RHIShaderStageBits::Compute, 0, sizeof(RasterScreenSettings));
    };
    auto const& cfg = *ctx.cfg;
    RasterScreenSettings const settings{.diffuseEnabled = diffuseEnabled,
                                        .specularEnabled = specularEnabled,
                                        .directEnabled = direct.diffuse != kInvalidHandle,
                                        .specularStrength = std::clamp(cfg.rasterReflectionStrength, 0.0f, 1.0f),
                                        .maxRoughness = std::clamp(cfg.rasterReflectionMaxRoughness, 0.01f, 1.0f),
                                        .maxDistance = std::max(cfg.rasterReflectionMaxDistance, 1e-3f),
                                        .originBias = std::max(cfg.rasterReflectionOriginBias, 0.0f),
                                        .depthTolerance = std::clamp(cfg.rasterReflectionDepthTolerance, 0.0f, 0.1f),
                                        .screenFade = std::clamp(cfg.rasterReflectionScreenFade, 0.0f, 0.5f),
                                        .diffuse = MakeRasterDiffuseSettings(cfg)};
    auto setConstants = [settings](PassHandle pass, Renderer* renderer, RHICommandList* cmd)
    {
        renderer->CmdSetPipeline(pass, cmd);
        renderer->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, 0, settings);
    };

    r->CreatePass(
        diffuseEnabled || specularEnabled ? "RT Screen Diffuse and Glossy Trace" : "Direct Lighting RELAX Inputs",
        RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle pass, Renderer* renderer)
        {
            auto shader =
                halfRes ? "Data/Shaders/ECSRasterScreenTrace_Half.spv" : "Data/Shaders/ECSRasterScreenTrace.spv";
            if (denoise)
                shader = halfRes ? "Data/Shaders/ECSRasterScreenTrace_Guides_Half.spv"
                                 : "Data/Shaders/ECSRasterScreenTrace_Guides.spv";
            renderer->BindShader(pass, RHIShaderStageBits::Compute, "main",
                                 renderer->GetApplication()->ResolveRelativePathBase(shader));
            bindSurface(pass, renderer);
            BindRasterScreenTraceScene(ctx, pass, renderer, materialSampler);
            if (denoise && halfRes)
            {
                RHITextureViewDesc const motionView{.format = motionFormat,
                                                    .range = RHITextureSubresourceRange::Create()};
                renderer->BindTextureSRV(pass, motionVectors, "fullMotion", kCompute, motionView);
                renderer->BindTextureUAV(pass, signals.motionVectors, "reducedMotion", kCompute, motionView);
            }
            renderer->BindTextureSampler(pass, environmentSampler, "environmentSampler");
            renderer->BindTextureUAV(pass, signals.diffuse, "rawDiffuse", kCompute, color);
            renderer->BindTextureUAV(pass, signals.specular, "rawSpecular", kCompute, color);
            if (denoise)
            {
                renderer->BindTextureUAV(pass, guides.normalRoughness, "normalRoughness", kCompute,
                                         {.format = kRelaxNormalFormat, .range = RHITextureSubresourceRange::Create()});
                renderer->BindTextureUAV(pass, guides.linearDepth, "linearDepth", kCompute,
                                         {.format = kRelaxDepthFormat, .range = RHITextureSubresourceRange::Create()});
            }
        },
        [=](PassHandle pass, Renderer* renderer, RHICommandList* cmd)
        {
            setConstants(pass, renderer, cmd);
            renderer->CmdBindDescriptorSet(pass, cmd, "gTextures2D", textures->GetDescriptorSet());
            renderer->CmdDispatch(pass, cmd, {traceExtent.x, traceExtent.y, 1});
        });

#if FOUNDATION_WITH_NRD
    if (denoise)
        BuildRelaxPass(r, *ctx.gpu, ctx.globals, *ctx.cfg, guides, signals, RelaxCamera::Raster);
#endif
    constexpr auto aovUsage = RHITextureUsageBits::TransferSource | RHITextureUsageBits::RenderTarget;
    auto diffuse = create("Raster composed diffuse lighting", kFormat, ctx.extent, aovUsage);
    auto specular = create("Raster composed specular lighting", kFormat, ctx.extent, aovUsage);
    r->CreatePass(
        "Raster screen lighting compose", RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle pass, Renderer* renderer)
        {
            renderer->BindShader(pass, RHIShaderStageBits::Compute, "main",
                                 renderer->GetApplication()->ResolveRelativePathBase(
                                     halfRes ? "Data/Shaders/ECSRasterScreenCompose_Half.spv"
                                             : "Data/Shaders/ECSRasterScreenCompose.spv"));
            bindSurface(pass, renderer);
            if (halfRes)
            {
                renderer->BindTextureSRV(pass, ctx.screenHiZ.Current(), "screenHiZ", kCompute,
                                         {.format = kRelaxDepthFormat, .range = RHITextureSubresourceRange::Create()});
                renderer->BindTextureSRV(
                    pass, ctx.instanceID, "instanceID", kCompute,
                    {.format = RHIResourceFormat::R32Uint, .range = RHITextureSubresourceRange::Create()});
            }
            renderer->BindTextureSRV(pass, signals.diffuse, "diffuseSignal", kCompute, color);
            renderer->BindTextureSRV(pass, signals.specular, "specularSignal", kCompute, color);
            renderer->BindTextureSRV(pass, specularEnabled ? environmentSpecular : ctx.specular, "environmentSpecular",
                                     kCompute, color);
            renderer->BindTextureUAV(pass, diffuse, "outputDiffuse", kCompute, color);
            renderer->BindTextureUAV(pass, specular, "outputSpecular", kCompute, color);
        },
        [=](PassHandle pass, Renderer* renderer, RHICommandList* cmd)
        {
            setConstants(pass, renderer, cmd);
            renderer->CmdBindDescriptorSet(pass, cmd, "gTextures2D", textures->GetDescriptorSet());
            renderer->CmdDispatch(pass, cmd, {ctx.extent.x, ctx.extent.y, 1});
        });
    ctx.diffuse = diffuse;
    ctx.specular = specular;
}
