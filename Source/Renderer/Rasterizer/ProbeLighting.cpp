#include "ProbeLighting.hpp"
#include "../Shaders/RasterParams.h"

RHITextureViewDesc ProbeGIView(uint32_t layers)
{
    return {.format = RHIResourceFormat::R32Uint, .dimension = RHITextureDimension::E2DArray,
            .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color, 0, 1, 0, layers)};
}

void BindProbeField(Renderer* r, PassHandle pass, RendererResources const& gpu,
                    ResourceHandle sampler, bool exactVisibility)
{
    constexpr auto stage = RHIPipelineStageBits::ComputeShader;
    if (exactVisibility)
        r->BindAccelerationStructureSRV(pass, gpu.tlas, stage, "probeTLAS");
    r->BindBufferStorageRead(pass, gpu.probeSpatial, stage, "spatial");
    r->BindBufferStorageRead(pass, gpu.probeVolumeBuffer, stage, "volumes");
    r->BindBufferStorageRead(pass, gpu.probeAtlasData, stage, "probes");
    r->BindTextureSampler(pass, sampler, "probeSampler");
    r->BindDescriptorSetRead(pass, "probeMasks", gpu.textures3D->GetDescriptorSetLayout());
    r->BindDescriptorSetRead(pass, "gTextures3D", gpu.textures3D->GetDescriptorSetLayout());
}

void CmdSetProbePipeline(Renderer* r, PassHandle pass, RHICommandList* cmd, RendererResources const& gpu)
{
    // Standalone raster graphs can omit the shared scene update pass.
    if (!gpu.updatePassScheduled && !gpu.accelerationStructuresPrepared)
        gpu.scene->UploadProbeAtlas(cmd);
    r->CmdSetPipeline(pass, cmd);
    r->CmdBindDescriptorSet(pass, cmd, "probeMasks", gpu.textures3D->GetDescriptorSet());
    r->CmdBindDescriptorSet(pass, cmd, "gTextures3D", gpu.textures3D->GetDescriptorSet());
}

uint32_t BindProbeAO(RasterFeatureContext const& ctx, PassHandle pass, Renderer* r)
{
    // A custom feature may replace or modify AO after GTAO.
    bool sampleAO = ctx.ambientOcclusion != kInvalidHandle;
    bool upsampleAO = sampleAO && ctx.gtaoUpsample != kInvalidHandle &&
        std::ranges::any_of(r->GetTrackedResources()[ctx.ambientOcclusion].lastSubresourceStates,
            [&](auto const& state)
            {
                return state.layer == 0 && state.mip == 0 && state.aspect == RHITextureAspectFlagBits::Color &&
                       state.producer == ctx.gtaoUpsample;
            });
    auto ao = upsampleAO ? ctx.gtaoHalf : ctx.ambientOcclusion;
    r->BindTextureSRV(pass, sampleAO ? ao : ctx.gbuffer0, "ao", RHIPipelineStageBits::ComputeShader,
        {.format = sampleAO ? ctx.ambientFormat : RHIResourceFormat::R8G8B8A8Unorm,
         .range = RHITextureSubresourceRange::Create()});
    return upsampleAO ? kProbeAOHalf : sampleAO ? kProbeAOFull : kProbeAONeutral;
}

ResourceHandle BuildProbeDebug(RasterFeatureContext const& ctx, RendererResources const& gpu, bool exactVisibility)
{
    auto full = ctx.extent;
    constexpr auto format = RHIResourceFormat::R8G8B8A8Unorm;
    uint32_t mode = ctx.cfg->probeDebug;
    auto output = ctx.renderer->CreateResource("Probe debug",
        RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                       .extent = {full.x, full.y, 1}, .format = format});
    constexpr auto clamp = RHIDeviceSampler::SamplerDesc::AddressMode::ClampToEdge;
    auto sampler = ctx.renderer->CreateSampler({.addressMode = {.u = clamp, .v = clamp, .w = clamp}});
    ctx.renderer->CreatePass("Probe debug", RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle pass, Renderer* r)
        {
            constexpr auto stage = RHIPipelineStageBits::ComputeShader;
            auto range = RHITextureSubresourceRange::Create();
            auto shader = exactVisibility ? "Data/Shaders/ECSProbeExact.spv" : "Data/Shaders/ECSProbeLighting.spv";
            r->BindShader(pass, RHIShaderStageBits::Compute, "main", r->GetApplication()->ResolveRelativePathBase(shader));
            r->BindPushConstant(pass, RHIShaderStageBits::Compute, 0, sizeof(mode));
            BindProbeField(r, pass, gpu, sampler, exactVisibility);
            r->BindBufferUniform(pass, ctx.globalUBO, stage, "globalParams");
            r->BindTextureSRV(pass, ctx.gbuffer0, "RT0", stage, {.format = RHIResourceFormat::R8G8B8A8Unorm, .range = range});
            r->BindTextureSRV(pass, ctx.gbuffer1, "RT1", stage, {.format = RHIResourceFormat::A2B10G10R10Unorm, .range = range});
            r->BindTextureSRV(pass, ctx.depth, "depth", stage, {.format = RHIResourceFormat::D32SignedFloat,
                .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
            r->BindTextureUAV(pass, output, "ambient", stage, {.format = format, .range = range});
        },
        [=](PassHandle pass, Renderer* r, RHICommandList* cmd)
        {
            CmdSetProbePipeline(r, pass, cmd, gpu);
            r->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, 0, mode);
            r->CmdDispatch(pass, cmd, {full.x, full.y, 1});
        });
    return output;
}
