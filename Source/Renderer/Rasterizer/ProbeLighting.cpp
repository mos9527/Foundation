#include "ProbeLighting.hpp"
#include "../Shaders/RasterParams.h"

namespace
{
    constexpr auto kReflectionFormat = RHIResourceFormat::R16G16SignedFloat; // Directional luminance and APV support.
}

void BuildProbeLighting(RasterFeatureContext& ctx, RendererResources const& gpu, bool exactVisibility, bool normalizeReflections)
{
    const auto& cfg = *ctx.cfg;
    auto full = ctx.extent;
    auto format = cfg.probeDebug ? RHIResourceFormat::R8G8B8A8Unorm : RHIResourceFormat::R16G16B16A16SignedFloat;
    uint2 display{cfg.probeDebug, cfg.probeDebug == 6 || (!cfg.probeDebug && cfg.probeSpecularOcclusion)};
    RHITextureDesc desc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                        .extent = {full.x, full.y, 1}, .format = format};
    auto ambient = ctx.renderer->CreateResource("Probe ambient lighting", desc);
    desc.format = kReflectionFormat;
    auto reflection = normalizeReflections ?
        ctx.renderer->CreateResource("Directional irradiance for reflection probes", desc) : kInvalidHandle;
    bool sampleAO = !cfg.probeDebug && ctx.ambientOcclusion != kInvalidHandle;
    constexpr auto clamp = RHIDeviceSampler::SamplerDesc::AddressMode::ClampToEdge;
    auto sampler = ctx.renderer->CreateSampler({.addressMode = {.u = clamp, .v = clamp, .w = clamp}});
    ctx.renderer->CreatePass("Probe lighting", RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle pass, Renderer* r)
        {
            constexpr auto stage = RHIPipelineStageBits::ComputeShader;
            auto range = RHITextureSubresourceRange::Create();
            // A custom feature may replace or modify AO after GTAO.
            bool upsampleAO = sampleAO && ctx.gtaoUpsample != kInvalidHandle &&
                std::ranges::any_of(r->GetTrackedResources()[ctx.ambientOcclusion].lastSubresourceStates,
                    [&](auto const& state)
                    {
                        return state.layer == 0 && state.mip == 0 && state.aspect == RHITextureAspectFlagBits::Color &&
                               state.producer == ctx.gtaoUpsample;
                    });
            uint32_t mode = upsampleAO ? kProbeAOHalf :
                            sampleAO ? kProbeAOFull : kProbeAONeutral;
            auto shader = exactVisibility ? "ECSProbeExact" : "ECSProbeLighting";
            auto path = Format("Data/Shaders/{}{}.spv", shader, normalizeReflections ? "_Reflections" : "");
            r->BindShader(pass, RHIShaderStageBits::Compute, "main",
                          r->GetApplication()->ResolveRelativePathBase(path), AsBytes(AsSpan(mode)));
            r->BindPushConstant(pass, RHIShaderStageBits::Compute, 0, sizeof(display));
            if (exactVisibility)
                r->BindAccelerationStructureSRV(pass, gpu.tlas, stage, "probeTLAS");
            r->BindBufferStorageRead(pass, gpu.probeSpatial, stage, "spatial");
            r->BindBufferUniform(pass, ctx.globalUBO, stage, "globalParams");
            r->BindBufferStorageRead(pass, gpu.probeVolumeBuffer, stage, "volumes");
            r->BindBufferStorageRead(pass, gpu.probeAtlasData, stage, "probes");
            r->BindTextureSRV(pass, ctx.gbuffer0, "RT0", stage, {.format = RHIResourceFormat::R8G8B8A8Unorm, .range = range});
            r->BindTextureSRV(pass, ctx.gbuffer1, "RT1", stage, {.format = RHIResourceFormat::A2B10G10R10Unorm, .range = range});
            r->BindTextureSRV(pass, ctx.depth, "depth", stage, {.format = RHIResourceFormat::D32SignedFloat,
                .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
            r->BindTextureSampler(pass, sampler, "probeSampler");
            r->BindDescriptorSetRead(pass, "gTextures3D", gpu.textures3D->GetDescriptorSetLayout());
            auto ao = upsampleAO ? ctx.gtaoHalf : ctx.ambientOcclusion;
            r->BindTextureSRV(pass, sampleAO ? ao : ctx.gbuffer0, "ao", stage,
                {.format = sampleAO ? ctx.ambientFormat : RHIResourceFormat::R8G8B8A8Unorm, .range = range});
            r->BindTextureUAV(pass, ambient, "ambient", stage, {.format = format, .range = range});
            if (normalizeReflections)
                r->BindTextureUAV(pass, reflection, "reflection", stage,
                                  {.format = kReflectionFormat, .range = range});
        },
        [=](PassHandle pass, Renderer* r, RHICommandList* cmd)
        {
            // Standalone raster graphs can omit the shared scene update pass.
            if (!gpu.updatePassScheduled && !gpu.accelerationStructuresPrepared)
                gpu.scene->UploadProbeAtlas(cmd);
            r->CmdSetPipeline(pass, cmd);
            r->CmdBindDescriptorSet(pass, cmd, "gTextures3D", gpu.textures3D->GetDescriptorSet());
            r->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, 0, display);
            r->CmdDispatch(pass, cmd, {full.x, full.y, 1});
        });
    ctx.ambientOcclusion = ambient;
    ctx.reflectionIrradiance = reflection;
    ctx.ambientFormat = format;
}

void BindReflectionProbes(RasterFeatureContext const& ctx, PassHandle pass, Renderer* renderer)
{
    constexpr auto stage = RHIPipelineStageBits::ComputeShader;
    renderer->BindBufferStorageRead(pass, ctx.reflectionProbeBuffer, stage, "reflectionProbes");
    bool normalized = ctx.reflectionIrradiance != kInvalidHandle;
    renderer->BindTextureSRV(pass, normalized ? ctx.reflectionIrradiance : ctx.gbuffer0, "reflectionIrradiance", stage,
        {.format = normalized ? kReflectionFormat : RHIResourceFormat::R8G8B8A8Unorm,
         .range = RHITextureSubresourceRange::Create()});
}
