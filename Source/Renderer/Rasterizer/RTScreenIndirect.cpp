#include "RTScreenIndirect.hpp"
#include <algorithm>

namespace
{
    constexpr auto kCompute = RHIPipelineStageBits::ComputeShader;
    constexpr auto kFormat = RHIResourceFormat::R16G16B16A16SignedFloat;
} // namespace

RasterDiffuseSettings MakeRasterDiffuseSettings(RendererConfig const& cfg)
{
    return {
        .bounces = std::clamp(cfg.rasterIndirectBounces, 1u, 4u),
        .samples = std::clamp(cfg.rasterIndirectSamples, 1u, 8u),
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
    renderer->BindBufferStorageRead(pass, ctx.instanceBuffer, kCompute, "instances");
    renderer->BindBufferStorageRead(pass, ctx.materialBuffer, kCompute, "materials");
    renderer->BindBufferStorageRead(pass, ctx.primitiveBuffer, kCompute, "staticPrimitives");
    renderer->BindBufferStorageRead(pass, ctx.dynamicPrimitiveBuffer, kCompute, "dynamicPrimitives");
    renderer->BindTextureSRV(
        pass, ctx.instanceID, "instanceID", kCompute,
        {.format = RHIResourceFormat::R32Uint, .range = RHITextureSubresourceRange::Create()});
    renderer->BindTextureSampler(pass, materialSampler, "materialSampler");
    renderer->BindDescriptorSetRead(pass, "gTextures2D", ctx.gpu->GetTexture2DPool()->GetDescriptorSetLayout());
}

void BuildRasterRTScreenIndirect(RasterFeatureContext& ctx)
{
    auto* r = ctx.renderer;
    auto* textures = ctx.gpu->GetTexture2DPool();
    auto materialSampler = r->CreateSampler(MakeTextureSamplerDesc(*ctx.cfg));
    auto const settings = MakeRasterDiffuseSettings(*ctx.cfg);
    auto output = r->CreateResource(
        "Raster Indirect Diffuse",
        RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage |
                                RHITextureUsageBits::TransferSource | RHITextureUsageBits::RenderTarget,
                       .extent = {ctx.extent.x, ctx.extent.y, 1}, .format = kFormat});
    r->CreatePass(
        "RT Screen Diffuse Trace", RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle pass, Renderer* renderer)
        {
            renderer->BindShader(
                pass, RHIShaderStageBits::Compute, "main",
                renderer->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSRTScreenIndirect.spv"));
            BindRasterDiffuseSurface(ctx, pass, renderer);
            BindRasterScreenTraceScene(ctx, pass, renderer, materialSampler);
            renderer->BindTextureUAV(pass, output, "outputDiffuse", kCompute,
                                     {.format = kFormat, .range = RHITextureSubresourceRange::Create()});
            renderer->BindPushConstant(pass, RHIShaderStageBits::Compute, 0, sizeof(RasterDiffuseSettings));
        },
        [=](PassHandle pass, Renderer* renderer, RHICommandList* cmd)
        {
            renderer->CmdSetPipeline(pass, cmd);
            renderer->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, 0, settings);
            renderer->CmdBindDescriptorSet(pass, cmd, "gTextures2D", textures->GetDescriptorSet());
            renderer->CmdDispatch(pass, cmd, {ctx.extent.x, ctx.extent.y, 1});
        });
    ctx.diffuse = output;
}
