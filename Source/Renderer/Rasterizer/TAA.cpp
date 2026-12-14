#include "TAA.hpp"
#include "../Shaders/RasterParams.h"
#include <algorithm>

void TAAFeatureCallback(RasterFeatureContext& ctx, void const* configPtr)
{
    CHECK(configPtr);
    CHECK(ctx.renderer && ctx.globals);
    CHECK(ctx.globalUBO != kInvalidHandle);
    CHECK(ctx.diffuse != kInvalidHandle && ctx.specular != kInvalidHandle);

    auto const* config = static_cast<TAAConfig const*>(configPtr);
    auto* renderer = ctx.renderer;
    ctx.globals->accumulatedFrames = 0u;
    uint32_t const w = ctx.extent.x;
    uint32_t const h = ctx.extent.y;

    RHITextureDesc desc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage |
                                 RHITextureUsageBits::TransferSource,
                        .extent = {w, h, 1}, .format = ctx.aovFormat};
    auto DiffuseHistory = renderer->CreateTemporalResource("TAA Diffuse History", desc);
    auto SpecularHistory = renderer->CreateTemporalResource("TAA Specular History", desc);

    renderer->CreatePass(
        "TAA Resolve", RHIDeviceQueueType::Compute, 0u,
        [=](PassHandle self, Renderer* r)
        {
            r->BindShader(self, RHIShaderStageBits::Compute, "main",
                          r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSTAA.spv"));
            RHITextureViewDesc const view{.format = ctx.aovFormat, .range = RHITextureSubresourceRange::Create()};
            r->BindTextureSRV(self, ctx.diffuse, "currentDiffuse", RHIPipelineStageBits::ComputeShader, view);
            r->BindTextureSRV(self, ctx.specular, "currentSpecular", RHIPipelineStageBits::ComputeShader, view);
            r->BindTextureSRV(self, DiffuseHistory.Previous(), "historyDiffuse",
                              RHIPipelineStageBits::ComputeShader, view);
            r->BindTextureSRV(self, SpecularHistory.Previous(), "historySpecular",
                              RHIPipelineStageBits::ComputeShader, view);
            r->BindTextureUAV(self, DiffuseHistory.Current(), "outputDiffuse", RHIPipelineStageBits::ComputeShader,
                              view);
            r->BindTextureUAV(self, SpecularHistory.Current(), "outputSpecular", RHIPipelineStageBits::ComputeShader,
                              view);
            r->BindPushConstant(self, RHIShaderStageBits::Compute, 0, sizeof(TAAPushConstants));
        },
        [=, resetFrame = uint64_t{}](PassHandle self, Renderer* r, RHICommandList* cmd) mutable
        {
            // This resolve accepts or rejects history for the entire view. Track its
            // age once, including resource invalidations independent of camera cuts.
            auto frame = r->GetFrame();
            if (!ctx.globals->accumulatedFrames || !r->IsPreviousValid(DiffuseHistory) ||
                !r->IsPreviousValid(SpecularHistory))
                resetFrame = frame;
            float age = float(std::min<uint64_t>(frame - resetFrame, ctx.globals->accumulatedFrames));
            TAAPushConstants const push{
                .historyWeight = std::min(std::clamp(config->historyWeight, 0.0f, 0.99f), age / (age + 1.0f)),
                .neighborhoodClamp = config->neighborhoodClamp ? 1u : 0u,
                .frameIndex = uint32_t(frame),
                .packedHDR = ctx.aovFormat == RHIResourceFormat::B10G11R11Ufloat,
            };
            r->CmdSetPipeline(self, cmd);
            r->CmdSetPushConstant(self, cmd, RHIShaderStageBits::Compute, 0, push);
            r->CmdDispatch(self, cmd, {w, h, 1});
        });

    ctx.diffuse = DiffuseHistory.Current();
    ctx.specular = SpecularHistory.Current();
}
