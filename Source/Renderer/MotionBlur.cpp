#include "Postprocess.hpp"

namespace Postprocess
{
namespace
{
struct BlurPush
{
    float shutterFrames;
    uint32_t maxSamples;
};

void BuildMotionBlur(FeatureContext& ctx, void const* config)
{
    auto* state = static_cast<MotionBlurConfig const*>(config);
    auto* renderer = ctx.renderer;
    auto& out = ctx.outputs;
    auto const extent = out.extent;
    auto const color = RHITextureSubresourceRange::Create();
    auto const depth = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth);
    RHITextureViewDesc const motionView{.format = RHIResourceFormat::R16G16SignedFloat, .range = color};
    RHITextureViewDesc const depthView{.format = RHIResourceFormat::D32SignedFloat, .range = depth};
    auto motion = ctx.MotionVectors();
    auto tiles = renderer->CreateResource("Motion blur tile velocities",
        RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                       .extent = {(extent.x + 15u) / 16u, (extent.y + 15u) / 16u, 1}, .format = motionView.format});
    renderer->CreatePass("Motion blur tile velocities", RHIDeviceQueueType::Compute, 0u,
        [=](PassHandle pass, Renderer* r)
        {
            auto stage = RHIPipelineStageBits::ComputeShader;
            r->BindShader(pass, RHIShaderStageBits::Compute, "main",
                          r->GetApplication()->ResolveRelativePathBase("Data/Shaders/MotionBlurTiles.spv"));
            r->BindTextureSRV(pass, motion, "motionVectors", stage, motionView);
            r->BindTextureUAV(pass, tiles, "tileMotion", stage, motionView);
        },
        [=](PassHandle pass, Renderer* r, RHICommandList* cmd)
        {
            r->CmdSetPipeline(pass, cmd);
            r->CmdDispatch(pass, cmd, {extent.x, extent.y, 1});
        });

    RHITextureViewDesc const aovView{.format = out.aovFormat, .range = color};
    RHITextureDesc const target{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                                .extent = {extent.x, extent.y, 1}, .format = out.aovFormat};
    auto blurredDiffuse = renderer->CreateResource("Motion blurred diffuse", target);
    auto blurredSpecular = renderer->CreateResource("Motion blurred specular", target);
    renderer->CreatePass("Motion blur", RHIDeviceQueueType::Compute, 0u,
        [=](PassHandle pass, Renderer* r)
        {
            auto stage = RHIPipelineStageBits::ComputeShader;
            r->BindShader(pass, RHIShaderStageBits::Compute, "main",
                          r->GetApplication()->ResolveRelativePathBase("Data/Shaders/MotionBlur.spv"));
            r->BindTextureSRV(pass, motion, "motionVectors", stage, motionView);
            r->BindTextureSRV(pass, tiles, "tileMotion", stage, motionView);
            r->BindTextureSRV(pass, out.depth.Current(), "sceneDepth", stage, depthView);
            r->BindTextureSRV(pass, out.instanceID, "sceneID", stage, {.format = RHIResourceFormat::R32Uint, .range = color});
            r->BindTextureSRV(pass, out.diffuse, "diffuse", stage, aovView);
            r->BindTextureSRV(pass, out.specular, "specular", stage, aovView);
            r->BindTextureUAV(pass, blurredDiffuse, "blurredDiffuse", stage, aovView);
            r->BindTextureUAV(pass, blurredSpecular, "blurredSpecular", stage, aovView);
            r->BindPushConstant(pass, RHIShaderStageBits::Compute, 0, sizeof(BlurPush));
        },
        [=](PassHandle pass, Renderer* r, RHICommandList* cmd)
        {
            float const shutter = r->GetFrame() ? state->shutterMs * 0.001f / std::max(state->frameSeconds, 1e-5f) : 0.0f;
            r->CmdSetPipeline(pass, cmd);
            r->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, 0,
                                  BlurPush{shutter, std::clamp(state->maxSamples, 1u, 32u)});
            r->CmdDispatch(pass, cmd, {extent.x, extent.y, 1});
        });
    out.diffuse = blurredDiffuse;
    out.specular = blurredSpecular;
}
} // namespace

Feature MotionBlurFeature(MotionBlurConfig const* config)
{
    CHECK(config);
    return {.config = config, .injectionPoint = InjectionPoint::AfterRenderer, .callback = BuildMotionBlur};
}
} // namespace Postprocess
