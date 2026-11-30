#include "RTScreenDenoise.hpp"
#include "RTScreenIndirect.hpp"
#include <algorithm>
#include "../Relax.hpp"

namespace
{
    constexpr auto kCompute = RHIPipelineStageBits::ComputeShader;
    constexpr auto kFormat = RHIResourceFormat::R16G16B16A16SignedFloat;
    struct RasterRelaxSettings
    {
        uint32_t diffuseEnabled, specularEnabled, directEnabled;
        float specularStrength;
        float maxRoughness, maxDistance, originBias, depthTolerance, screenFade;
        RasterDiffuseSettings diffuse;
    };
    static_assert(sizeof(RasterRelaxSettings) == 64);
} // namespace

void BuildRasterRTScreenDenoise(RasterFeatureContext& ctx, ResourceHandle environmentSpecular, RasterDirectSamples direct,
                                bool diffuseEnabled, bool specularEnabled, ResourceHandle motionVectors)
{
    auto* r = ctx.renderer;
    auto* textures = ctx.gpu->GetTexture2DPool();
    auto create = [&](StringView name, RHIResourceFormat format, RHITextureUsage extra = {})
    {
        return r->CreateResource(
            name,
            RHITextureDesc{.usage = RHITextureUsageBits::SampledImage | RHITextureUsageBits::StorageImage | extra,
                           .extent = {ctx.extent.x, ctx.extent.y, 1},
                           .format = format});
    };
    RHITextureViewDesc const color{.format = kFormat, .range = RHITextureSubresourceRange::Create()};
    RelaxGuides guides{
        .normalRoughness = create("Raster RELAX normal and roughness", kRelaxNormalFormat),
        .linearDepth = create("Raster RELAX view depth", kRelaxDepthFormat),
    };
    RendererOutputs signals{};
    signals.extent = ctx.extent;
    signals.motionVectors = motionVectors;
    signals.aovFormat = kFormat;
    signals.diffuse = create("Raster diffuse radiance and hit distance", kFormat);
    signals.specular = create("Raster glossy radiance and hit distance", kFormat);
    auto materialSampler = r->CreateSampler(MakeTextureSamplerDesc(*ctx.cfg));
    using Address = RHIDeviceSampler::SamplerDesc::AddressMode;
    auto environmentSampler =
        r->CreateSampler({.addressMode = {Address::Repeat, Address::ClampToEdge, Address::ClampToEdge}});
    auto bindSurface = [=](PassHandle pass, Renderer* renderer)
    {
        BindRasterDiffuseSurface(ctx, pass, renderer);
        renderer->BindTextureSRV(pass, ctx.specular, "baseSpecular", kCompute, color);
        renderer->BindTextureSRV(pass, direct.diffuse != kInvalidHandle ? direct.diffuse : ctx.diffuse,
                                 "sampledDirectDiffuse", kCompute, color);
        renderer->BindTextureSRV(pass, direct.specular != kInvalidHandle ? direct.specular : ctx.specular,
                                 "sampledDirectSpecular", kCompute, color);
        renderer->BindPushConstant(pass, RHIShaderStageBits::Compute, 0, sizeof(RasterRelaxSettings));
    };
    auto setConstants = [=](PassHandle pass, Renderer* renderer, RHICommandList* cmd)
    {
        auto const& cfg = *ctx.cfg;
        RasterRelaxSettings settings{
            .diffuseEnabled = diffuseEnabled,
            .specularEnabled = specularEnabled,
            .directEnabled = direct.diffuse != kInvalidHandle,
            .specularStrength = std::clamp(cfg.rasterReflectionStrength, 0.0f, 1.0f),
            .maxRoughness = std::clamp(cfg.rasterReflectionMaxRoughness, 0.01f, 1.0f),
            .maxDistance = std::max(cfg.rasterReflectionMaxDistance, 1e-3f),
            .originBias = std::max(cfg.rasterReflectionOriginBias, 0.0f),
            .depthTolerance = std::clamp(cfg.rasterReflectionDepthTolerance, 0.0f, 0.1f),
            .screenFade = std::clamp(cfg.rasterReflectionScreenFade, 0.0f, 0.5f),
            .diffuse = MakeRasterDiffuseSettings(cfg)};
        renderer->CmdSetPipeline(pass, cmd);
        renderer->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, 0, settings);
    };

    r->CreatePass(
        diffuseEnabled || specularEnabled ? "RT Screen Diffuse and Glossy Trace" : "Direct Lighting RELAX Inputs",
        RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle pass, Renderer* renderer)
        {
            renderer->BindShader(
                pass, RHIShaderStageBits::Compute, "main",
                renderer->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSRasterRelaxInputs.spv"));
            bindSurface(pass, renderer);
            BindRasterScreenTraceScene(ctx, pass, renderer, materialSampler);
            renderer->BindTextureSampler(pass, environmentSampler, "environmentSampler");
            renderer->BindTextureUAV(pass, signals.diffuse, "rawDiffuse", kCompute, color);
            renderer->BindTextureUAV(pass, signals.specular, "rawSpecular", kCompute, color);
            renderer->BindTextureUAV(
                pass, guides.normalRoughness, "normalRoughness", kCompute,
                {.format = kRelaxNormalFormat, .range = RHITextureSubresourceRange::Create()});
            renderer->BindTextureUAV(pass, guides.linearDepth, "linearDepth", kCompute,
                                     {.format = kRelaxDepthFormat, .range = RHITextureSubresourceRange::Create()});
        },
        [=](PassHandle pass, Renderer* renderer, RHICommandList* cmd)
        {
            setConstants(pass, renderer, cmd);
            renderer->CmdBindDescriptorSet(pass, cmd, "gTextures2D", textures->GetDescriptorSet());
            renderer->CmdDispatch(pass, cmd, {ctx.extent.x, ctx.extent.y, 1});
        });

    BuildRelaxPass(r, *ctx.gpu, ctx.globals, *ctx.cfg, guides, signals, RelaxCamera::Raster);
    constexpr auto aovUsage = RHITextureUsageBits::TransferSource | RHITextureUsageBits::RenderTarget;
    auto diffuse = create("Raster denoised diffuse lighting", kFormat, aovUsage);
    auto specular = create("Raster denoised specular lighting", kFormat, aovUsage);
    r->CreatePass(
        "Raster RELAX compose", RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle pass, Renderer* renderer)
        {
            renderer->BindShader(
                pass, RHIShaderStageBits::Compute, "main",
                renderer->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSRasterRelaxCompose.spv"));
            bindSurface(pass, renderer);
            renderer->BindTextureSRV(pass, signals.diffuse, "filteredDiffuse", kCompute, color);
            renderer->BindTextureSRV(pass, signals.specular, "filteredSpecular", kCompute, color);
            renderer->BindTextureSRV(pass, specularEnabled ? environmentSpecular : ctx.specular, "environmentSpecular",
                                     kCompute, color);
            renderer->BindTextureUAV(pass, diffuse, "outputDiffuse", kCompute, color);
            renderer->BindTextureUAV(pass, specular, "outputSpecular", kCompute, color);
        },
        [=](PassHandle pass, Renderer* renderer, RHICommandList* cmd)
        {
            setConstants(pass, renderer, cmd);
            renderer->CmdDispatch(pass, cmd, {ctx.extent.x, ctx.extent.y, 1});
        });
    ctx.diffuse = diffuse;
    ctx.specular = specular;
}
