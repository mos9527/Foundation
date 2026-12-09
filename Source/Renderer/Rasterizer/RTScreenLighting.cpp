#include "RTScreenLighting.hpp"
#include <algorithm>
#include "../Relax.hpp"
#include "../Shaders/RasterParams.h"

namespace
{
    constexpr auto kCompute = RHIPipelineStageBits::ComputeShader;
    constexpr auto kFormat = RHIResourceFormat::R16G16B16A16SignedFloat;

    RHIExtent2D LightingExtent(RasterFeatureContext const& ctx)
    {
        auto percent = std::clamp(ctx.cfg->rasterLightingScalePercent, 1u, 100u);
        return {(ctx.extent.x * percent + 99u) / 100u, (ctx.extent.y * percent + 99u) / 100u};
    }

    RasterDiffuseSettings MakeRasterDiffuseSettings(RendererConfig const& cfg)
    {
        return {.samples = std::clamp(cfg.rasterIndirectSamples, 1u, 8u),
                .maxDistance = std::max(cfg.rasterIndirectMaxDistance, 1e-3f),
                .originBias = std::max(cfg.rasterIndirectOriginBias, 0.0f),
                .depthTolerance = std::clamp(cfg.rasterIndirectDepthTolerance, 0.0f, 0.1f),
                .screenFade = std::clamp(cfg.rasterIndirectScreenFade, 0.0f, 0.5f),
                .strength = std::clamp(cfg.rasterIndirectStrength, 0.0f, 1.0f)};
    }

    void BindGBuffer(RasterFeatureContext const& ctx, PassHandle pass, Renderer* renderer)
    {
        renderer->BindBufferUniform(pass, ctx.globalUBO, kCompute, "globalParams");
        renderer->BindTextureSRV(
            pass, ctx.gbuffer0, "RT0", kCompute,
            {.format = RHIResourceFormat::R8G8B8A8Unorm, .range = RHITextureSubresourceRange::Create()});
        renderer->BindTextureSRV(
            pass, ctx.gbuffer1, "RT1", kCompute,
            {.format = RHIResourceFormat::A2B10G10R10Unorm, .range = RHITextureSubresourceRange::Create()});
        renderer->BindTextureSRV(pass, ctx.depth, "depth", kCompute,
                                 {.format = RHIResourceFormat::D32SignedFloat,
                                  .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
    }

    void BindSurface(RasterFeatureContext const& ctx, PassHandle pass, Renderer* renderer)
    {
        BindGBuffer(ctx, pass, renderer);
        renderer->BindBufferStorageRead(pass, ctx.lightBuffer, kCompute, "lights");
    }

    void BindRayScene(RasterFeatureContext const& ctx, PassHandle pass, Renderer* renderer,
                      ResourceHandle materialSampler)
    {
        renderer->BindAccelerationStructureSRV(pass, ctx.tlas, kCompute, "scene");
        renderer->BindBufferStorageRead(pass, ctx.instanceBuffer, kCompute, "instances");
        renderer->BindBufferStorageRead(pass, ctx.materialBuffer, kCompute, "materials");
        renderer->BindBufferStorageRead(pass, ctx.primitiveBuffer, kCompute, "staticPrimitives");
        renderer->BindBufferStorageRead(pass, ctx.dynamicPrimitiveBuffer, kCompute, "dynamicPrimitives");
        renderer->BindTextureSampler(pass, materialSampler, "materialSampler");
    }

    void BindScreenGeometry(RasterFeatureContext const& ctx, PassHandle pass, Renderer* renderer)
    {
        renderer->BindTextureSRV(pass, ctx.screenHiZ, "screenHiZ", kCompute,
                                 {.format = kRelaxDepthFormat, .range = RHITextureSubresourceRange::Create()});
        renderer->BindTextureSRV(pass, ctx.instanceID, "instanceID", kCompute,
                                 {.format = RHIResourceFormat::R32Uint, .range = RHITextureSubresourceRange::Create()});
    }
} // namespace

RasterDirectSamples BuildRasterDirect(RasterFeatureContext const& ctx, ResourceHandle lutSampler)
{
    auto* r = ctx.renderer;
    auto* textures = ctx.gpu->GetTexture2DPool();
    auto materialSampler = r->CreateSampler(MakeTextureSamplerDesc(*ctx.cfg));
    auto extent = LightingExtent(ctx);
    RHITextureDesc desc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                        .extent = {extent.x, extent.y, 1}, .format = kFormat};
    RasterDirectSamples direct{r->CreateResource("RT direct diffuse and distance", desc),
                               r->CreateResource("RT direct specular and visibility", desc)};
    direct.trace = r->CreatePass("Raster RT direct lighting", RHIDeviceQueueType::Compute, 0,
        [=](PassHandle pass, Renderer* renderer)
        {
            renderer->BindShader(pass, RHIShaderStageBits::Compute, "main",
                renderer->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSRasterDirect.spv"));
            BindSurface(ctx, pass, renderer);
            BindRayScene(ctx, pass, renderer, materialSampler);
            renderer->BindTextureSampler(pass, lutSampler, "gLutSampler");
            renderer->BindDescriptorSetRead(pass, "gTextures2D", textures->GetDescriptorSetLayout());
            RHITextureViewDesc color{.format = kFormat, .range = RHITextureSubresourceRange::Create()};
            renderer->BindTextureUAV(pass, direct.diffuse, "diffuseOutput", kCompute, color);
            renderer->BindTextureUAV(pass, direct.specular, "specularOutput", kCompute, color);
        },
        [=](PassHandle pass, Renderer* renderer, RHICommandList* cmd)
        {
            renderer->CmdSetPipeline(pass, cmd);
            renderer->CmdBindDescriptorSet(pass, cmd, "gTextures2D", textures->GetDescriptorSet());
            renderer->CmdDispatch(pass, cmd, {extent.x, extent.y, 1});
        });
    return direct;
}

void BuildRasterScreenLighting(RasterFeatureContext& ctx, ResourceHandle environmentSpecular,
                                 RasterDirectSamples direct, bool diffuseEnabled, bool specularEnabled,
                                 ResourceHandle motionVectors, ResourceHandle lutSampler)
{
    auto* r = ctx.renderer;
    auto* textures = ctx.gpu->GetTexture2DPool();
    auto traceExtent = LightingExtent(ctx);
    const bool scaled = traceExtent != ctx.extent;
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
        signals.motionVectors = scaled ? create("Raster RELAX motion", motionFormat, traceExtent) : motionVectors;
    }
    signals.aovFormat = kFormat;
    signals.diffuse = create("Raster diffuse radiance and hit distance", kFormat, traceExtent);
    signals.specular = create("Raster glossy radiance and hit distance", kFormat, traceExtent);
    using Address = RHIDeviceSampler::SamplerDesc::AddressMode;
    auto environmentSampler =
        r->CreateSampler({.addressMode = {Address::Repeat, Address::ClampToEdge, Address::ClampToEdge}});
    auto bindSurface = [=](PassHandle pass, Renderer* renderer)
    {
        BindSurface(ctx, pass, renderer);
        renderer->BindTextureSRV(
            pass, ctx.ambientOcclusion, "ambientOcclusion", kCompute,
            {.format = ctx.ambientFormat, .range = RHITextureSubresourceRange::Create()});
        renderer->BindTextureSRV(pass, ctx.diffuse, "baseDiffuse", kCompute, color);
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

    const uint32_t layers = (diffuseEnabled ? settings.diffuse.samples : 0u) + uint32_t(specularEnabled);
    RHITextureViewDesc hitView{.format = RHIResourceFormat::R32Uint, .dimension = RHITextureDimension::E2DArray,
        .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color, 0, 1, 0, std::max(layers, 1u))};
    // The direct-only resolve never reads hitPixels. Reuse the single-layer integer G-buffer for its descriptor.
    ResourceHandle hits = ctx.instanceID;
    if (layers)
    {
        hits = r->CreateResource("Screen-space hit pixels",
            RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                           .extent = {traceExtent.x, traceExtent.y, 1}, .format = hitView.format, .arrayLayers = layers});
        r->CreatePass("SSR and SSGI Hi-Z trace", RHIDeviceQueueType::Graphics, 0,
            [=](PassHandle pass, Renderer* renderer)
            {
                if (direct.trace != kInvalidHandle && renderer->IsAsyncComputeEnabled())
                    renderer->OrderPassSubmission(pass, direct.trace);
                renderer->BindShader(pass, RHIShaderStageBits::Compute, "main",
                    renderer->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSRasterScreenTrace.spv"));
                BindGBuffer(ctx, pass, renderer);
                renderer->BindTextureSRV(pass, ctx.screenHiZ, "screenHiZ", kCompute,
                    {.format = kRelaxDepthFormat, .range = RHITextureSubresourceRange::Create(
                        RHITextureAspectFlagBits::Color, 0, kScreenHiZMipLevels)});
                renderer->BindTextureUAV(pass, hits, "hitPixels", kCompute, hitView);
                renderer->BindPushConstant(pass, RHIShaderStageBits::Compute, 0, sizeof(RasterScreenSettings));
            },
            [=](PassHandle pass, Renderer* renderer, RHICommandList* cmd)
            {
                setConstants(pass, renderer, cmd);
                renderer->CmdDispatch(pass, cmd, {traceExtent.x, traceExtent.y, 1});
            });
    }
    r->CreatePass(
        diffuseEnabled || specularEnabled ? "Raster screen hit lighting resolve" : "Pack raster direct lighting",
        RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle pass, Renderer* renderer)
        {
            auto shader =
                scaled ? "Data/Shaders/ECSRasterScreenResolve_Scaled.spv" : "Data/Shaders/ECSRasterScreenResolve.spv";
            if (denoise)
                shader = scaled ? "Data/Shaders/ECSRasterScreenResolve_Guides_Scaled.spv"
                                 : "Data/Shaders/ECSRasterScreenResolve_Guides.spv";
            renderer->BindShader(pass, RHIShaderStageBits::Compute, "main",
                                 renderer->GetApplication()->ResolveRelativePathBase(shader));
            bindSurface(pass, renderer);
            renderer->BindTextureSRV(pass, hits, "hitPixels", kCompute, hitView);
            BindScreenGeometry(ctx, pass, renderer);
            if (denoise && scaled)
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
                                     scaled ? "Data/Shaders/ECSRasterScreenCompose_Scaled.spv"
                                             : "Data/Shaders/ECSRasterScreenCompose.spv"));
            bindSurface(pass, renderer);
            if (scaled)
                BindScreenGeometry(ctx, pass, renderer);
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
