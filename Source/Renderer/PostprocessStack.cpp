#include "Postprocess.hpp"
#include <RenderUtils/PSFullscreen.hpp>

namespace Postprocess
{
namespace
{
constexpr auto kFragment = RHIPipelineStageBits::FragmentShader;

struct ColorTarget
{
    ResourceHandle texture;
    RHIExtent2D extent;
    RHITextureViewDesc view;
};

// Keep the renderer's working precision, including RGBA32F progressive output.
template <typename Setup, typename Record>
ColorTarget ColorPass(Renderer* renderer, StringView name, RHIExtent2D extent, RHITextureViewDesc view,
                      const char* shader, Setup setup, Record record, Optional<uint32_t> specialization = {})
{
    auto target = renderer->CreateResource(name, RHITextureDesc{
        .usage = RHITextureUsageBits::RenderTarget | RHITextureUsageBits::SampledImage,
        .extent = {extent.x, extent.y, 1}, .format = view.format});
    RenderUtils::createPSFullscreenPassRTV(renderer, name, target, view, extent,
        [=](PassHandle p, Renderer* r)
        {
            r->BindShader(p, RHIShaderStageBits::Fragment, "fragMain", r->GetApplication()->ResolveRelativePathBase(shader),
                          specialization ? AsBytes(AsSpan(*specialization)) : Span<const char>{});
            setup(p, r);
        }, record);
    return {target, extent, view};
}

ColorTarget CurrentColor(FeatureContext const& ctx)
{
    return {ctx.color, ctx.colorExtent.x ? ctx.colorExtent : ctx.outputs.extent,
            {.format = ctx.outputs.aovFormat, .range = RHITextureSubresourceRange::Create()}};
}

void BuildCameraMeter(FeatureContext& ctx, void const* data)
{
    auto* config = static_cast<CameraMeterConfig const*>(data);

    auto const& out = ctx.outputs;
    auto result = ctx.renderer->CreateResource("Camera meter readings",
        RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Readback, .hostAccess = RHIResourceHostAccess::ReadWrite,
                                   .coherent = true},
                      .usage = RHIBufferUsageBits::StorageBuffer, .size = sizeof(CameraMeterReading)});
    ctx.cameraMeter = result;
    ctx.renderer->CreatePass("Camera metering", RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle p, Renderer* r)
        {
            constexpr auto stage = RHIPipelineStageBits::ComputeShader;
            r->MakePassUncullable(p);
            r->BindShader(p, RHIShaderStageBits::Compute, "main",
                          r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSCameraMeter.spv"));
            RHITextureViewDesc color{.format = out.aovFormat, .range = RHITextureSubresourceRange::Create()};
            r->BindTextureSRV(p, out.diffuse, "diffuse", stage, color);
            r->BindTextureSRV(p, out.specular, "specular", stage, color);
            r->BindTextureSRV(p, out.depth, "sceneDepth", stage, {.format = RHIResourceFormat::D32SignedFloat,
                .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
            r->BindBufferUniform(p, out.globalUBO, stage, "globalParams");
            r->BindBufferUnordered(p, result, stage, "readings");
            r->BindPushConstant(p, RHIShaderStageBits::Compute, 0, sizeof(MeterPush));
        },
        [config](PassHandle p, Renderer* r, RHICommandList* cmd)
        {
            if (!config->Enabled())
                return;
            r->CmdSetPipeline(p, cmd);
            MeterPush pc{config->autoExposure || config->histogram, config->autoFocus, config->focusPoint};
            r->CmdSetPushConstant(p, cmd, RHIShaderStageBits::Compute, 0, pc);
            cmd->Dispatch(1, 1, 1);
        });
}

void BuildDepthOfField(FeatureContext& ctx, void const*)
{
    const auto color = ctx.SceneColor();
    const auto scene = CurrentColor(ctx);
    const auto depth = ctx.outputs.depth;
    const RHITextureViewDesc depthView{.format = RHIResourceFormat::D32SignedFloat,
        .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)};
    const auto globals = ctx.outputs.globalUBO;
    // One nearest depth per tile bounds the foreground bokeh that can reach an adjacent tile.
    const RHIExtent2D tileExtent{(scene.extent.x + 15) / 16, (scene.extent.y + 15) / 16};
    auto tiles = ColorPass(ctx.renderer, "Depth of field tile depths", tileExtent,
        {.format = RHIResourceFormat::R32SignedFloat, .range = scene.view.range}, "Data/Shaders/EPSDepthOfFieldTiles.spv",
        [=](PassHandle p, Renderer* r) { r->BindTextureSRV(p, depth, "sceneDepth", kFragment, depthView); },
        FRecordDefault{});
    ctx.color = ColorPass(ctx.renderer, "Depth of field", scene.extent, scene.view, "Data/Shaders/EPSDepthOfField.spv",
        [=](PassHandle p, Renderer* r)
        {
            r->BindTextureSRV(p, color, "sceneColor", kFragment, scene.view);
            r->BindTextureSRV(p, depth, "sceneDepth", kFragment, depthView);
            r->BindTextureSRV(p, tiles.texture, "tileDepth", kFragment, tiles.view);
            r->BindBufferUniform(p, globals, kFragment, "globalParams");
        }, FRecordDefault{}).texture;
}

void BuildBloom(FeatureContext& ctx, void const* data)
{
    auto* config = static_cast<BloomConfig const*>(data);
    auto scene = CurrentColor(ctx);
    const bool split = scene.texture == kInvalidHandle;
    if (split)
        scene.texture = ctx.outputs.diffuse;
    const auto specular = ctx.outputs.specular;
    // Each level covers twice the radius. Stop at 1x1 for small lab targets.
    Array<ColorTarget, 6> levels{};
    levels[0] = scene;
    size_t last = 0;
    do
    {
        const auto src = levels[last];
        RHIExtent2D half{(src.extent.x + 1) / 2, (src.extent.y + 1) / 2};
        const bool first = last == 0;
        ++last;
        levels[last] = ColorPass(ctx.renderer, Format("Bloom downsample {}", last), half, src.view,
            "Data/Shaders/EPSBloomDown.spv",
            [=](PassHandle p, Renderer* r)
            {
                r->BindTextureSRV(p, src.texture, "source", kFragment, src.view);
                r->BindTextureSRV(p, first && split ? specular : src.texture, "specular", kFragment, src.view);
                r->BindPushConstant(p, RHIShaderStageBits::Fragment, 0, sizeof(float2));
            },
            [=](PassHandle p, Renderer* r, RHICommandList* cmd)
            {
                float2 params{first ? config->threshold : 0.f, first && split ? 1.f : 0.f};
                r->CmdSetPushConstant(p, cmd, RHIShaderStageBits::Fragment, 0, params);
            }, uint32_t(src.view.format == RHIResourceFormat::B10G11R11Ufloat));
    } while (last + 1 < levels.size() && (levels[last].extent.x > 1 || levels[last].extent.y > 1));

    using Address = RHIDeviceSampler::SamplerDesc::AddressMode;
    auto sampler = ctx.renderer->CreateSampler({.addressMode = {.u = Address::ClampToEdge, .v = Address::ClampToEdge}});
    auto glow = levels[last];
    while (last > 1)
    {
        auto base = levels[--last];
        glow = ColorPass(ctx.renderer, Format("Bloom upsample {}", last),
            base.extent, base.view, "Data/Shaders/EPSBloomUp.spv",
            [=](PassHandle p, Renderer* r)
            {
                r->BindTextureSRV(p, base.texture, "baseColor", kFragment, base.view);
                r->BindTextureSRV(p, glow.texture, "glow", kFragment, glow.view);
                r->BindTextureSampler(p, sampler, "linearClamp");
            }, FRecordDefault{});
    }
    ctx.bloom = glow.texture;
}
} // namespace

ResourceHandle FeatureContext::MotionVectors() const
{
    outputs.motionVectors = BuildGeometryMotionVectors(renderer, resources, outputs);
    return outputs.motionVectors;
}

ResourceHandle FeatureContext::SceneColor()
{
    if (color != kInvalidHandle)
        return color;
    const auto target = CurrentColor(*this);
    auto diffuse = outputs.diffuse, specular = outputs.specular;
    color = ColorPass(renderer, "Compose scene color", target.extent, target.view, "Data/Shaders/EPSSceneColor.spv",
        [=](PassHandle p, Renderer* r)
        {
            r->BindTextureSRV(p, diffuse, "diffuse", kFragment, target.view);
            r->BindTextureSRV(p, specular, "specular", kFragment, target.view);
        }, FRecordDefault{}, uint32_t(target.view.format == RHIResourceFormat::B10G11R11Ufloat)).texture;
    return color;
}

void BuildStack(FeatureContext& ctx, Span<const Feature> features)
{
    if (features.empty() || ctx.outputs.debugOutput != kInvalidHandle)
        return;
    BuildRenderFeatures(ctx, InjectionPoint::AfterRenderer, features, ctx.outputs.kind);
    BuildRenderFeatures(ctx, InjectionPoint::BeforeTonemapping, features, ctx.outputs.kind);
    BuildRenderFeatures(ctx, InjectionPoint::Reconstruction, features, ctx.outputs.kind);
    BuildRenderFeatures(ctx, InjectionPoint::PrepareDisplay, features, ctx.outputs.kind);
}

Feature BloomFeature(BloomConfig const* config)
{
    CHECK(config);
    return {.config = config, .injectionPoint = InjectionPoint::PrepareDisplay, .callback = BuildBloom};
}

Feature CameraMeterFeature(CameraMeterConfig const* config)
{
    CHECK(config);
    // Meter the untouched renderer outputs before motion blur or other scene-color effects.
    return {.order = -1, .config = config, .injectionPoint = InjectionPoint::AfterRenderer, .callback = BuildCameraMeter};
}

Feature DepthOfFieldFeature()
{
    return {.callback = BuildDepthOfField, .supportsRenderer = [](RendererKind kind)
        { return kind == RendererKind::Raster || kind == RendererKind::Realtime; }};
}
} // namespace Postprocess
