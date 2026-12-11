#include "ProbeLighting.hpp"
#include "../Shaders/RasterParams.h"

void BuildProbeLighting(RasterFeatureContext& ctx, RendererResources const& gpu, bool exactVisibility)
{
    const auto& cfg = *ctx.cfg;
    auto full = ctx.extent;
    auto grid = cfg.probeDebug || exactVisibility ? full : RasterLightingExtent(full, cfg.rasterProbeScalePercent);
    auto format = cfg.probeDebug ? RHIResourceFormat::R8G8B8A8Unorm : RHIResourceFormat::R16G16B16A16SignedFloat;
    uint2 diffuseDisplay{cfg.probeDebug, cfg.probeDebug == 6 || (!cfg.probeDebug && cfg.probeSpecularOcclusion)};
    auto texture = [&](StringView name, RHIExtent2D size)
    {
        return ctx.renderer->CreateResource(name,
            RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                           .extent = {size.x, size.y, 1}, .format = format});
    };
    auto addPass = [&](StringView name, RHIExtent2D size, ResourceHandle output, ResourceHandle samples, uint2 display)
    {
        bool reduced = size != full;
        bool reconstruct = samples != kInvalidHandle;
        bool sampleAO = display.x != kReflectionIrradiance && !reduced && !cfg.probeDebug && ctx.ambientOcclusion != kInvalidHandle;
        ctx.renderer->CreatePass(name, RHIDeviceQueueType::Graphics, 0,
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
                uint32_t mode = reduced ? kProbeReducedGather : upsampleAO ? kProbeAOHalf :
                                sampleAO ? kProbeAOFull : kProbeAONeutral;
                auto shader = reconstruct ? "Data/Shaders/ECSProbeReconstruct.spv" :
                              exactVisibility ? "Data/Shaders/ECSProbeExact.spv" : "Data/Shaders/ECSProbeLighting.spv";
                r->BindShader(pass, RHIShaderStageBits::Compute, "main",
                              r->GetApplication()->ResolveRelativePathBase(shader), AsBytes(AsSpan(mode)));
                r->BindPushConstant(pass, RHIShaderStageBits::Compute, 0, sizeof(display));
                if (exactVisibility)
                    r->BindAccelerationStructureSRV(pass, gpu.tlas, stage, "probeTLAS");
                r->BindBufferStorageRead(pass, gpu.probeSpatial, stage, "spatial");
                r->BindBufferUniform(pass, ctx.globalUBO, stage, "globalParams");
                r->BindBufferStorageRead(pass, gpu.probeVolumeBuffer, stage, "volumes");
                r->BindBufferStorageRead(pass, gpu.probeBuffer, stage, "probes");
                r->BindTextureSRV(pass, ctx.gbuffer0, "RT0", stage, {.format = RHIResourceFormat::R8G8B8A8Unorm, .range = range});
                r->BindTextureSRV(pass, ctx.gbuffer1, "RT1", stage, {.format = RHIResourceFormat::A2B10G10R10Unorm, .range = range});
                r->BindTextureSRV(pass, ctx.depth, "depth", stage, {.format = RHIResourceFormat::D32SignedFloat,
                    .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
                if (reconstruct)
                {
                    r->BindTextureSRV(pass, samples, "probeSamples", stage, {.format = format, .range = range});
                    r->BindTextureSRV(pass, ctx.instanceID, "instanceID", stage, {.format = RHIResourceFormat::R32Uint, .range = range});
                }
                auto ao = upsampleAO ? ctx.gtaoHalf : ctx.ambientOcclusion;
                r->BindTextureSRV(pass, sampleAO ? ao : ctx.gbuffer0, "ao", stage,
                    {.format = sampleAO ? ctx.ambientFormat : RHIResourceFormat::R8G8B8A8Unorm, .range = range});
                r->BindTextureUAV(pass, output, "ambient", stage, {.format = format, .range = range});
            },
            [=](PassHandle pass, Renderer* r, RHICommandList* cmd)
            {
                r->CmdSetPipeline(pass, cmd);
                r->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, 0, display);
                r->CmdDispatch(pass, cmd, {size.x, size.y, 1});
            });
    };

    auto output = texture("Probe ambient lighting", full);
    if (grid == full)
        addPass("Probe lighting", full, output, kInvalidHandle, diffuseDisplay);
    else
    {
        auto samples = texture("Probe lighting samples", grid);
        addPass("Probe lighting", grid, samples, kInvalidHandle, diffuseDisplay);
        addPass("Probe lighting upsample", full, output, samples, diffuseDisplay);
    }
    if (!cfg.probeDebug && gpu.scene->GetReflectionProbeCount())
    {
        ctx.reflectionIrradiance = texture("Directional irradiance for reflection probes", full);
        addPass("Reflection probe normalization", full, ctx.reflectionIrradiance, kInvalidHandle, {kReflectionIrradiance, 0});
    }
    ctx.ambientOcclusion = output;
    ctx.ambientFormat = format;
}

void BindReflectionProbes(RasterFeatureContext const& ctx, PassHandle pass, Renderer* renderer)
{
    constexpr auto stage = RHIPipelineStageBits::ComputeShader;
    renderer->BindBufferStorageRead(pass, ctx.reflectionProbeBuffer, stage, "reflectionProbes");
    bool normalized = ctx.reflectionIrradiance != kInvalidHandle;
    renderer->BindTextureSRV(pass, normalized ? ctx.reflectionIrradiance : ctx.gbuffer0, "reflectionIrradiance", stage,
        {.format = normalized ? RHIResourceFormat::R16G16B16A16SignedFloat : RHIResourceFormat::R8G8B8A8Unorm,
         .range = RHITextureSubresourceRange::Create()});
}
