#include "RTScreenLighting.hpp"
#include "ProbeLighting.hpp"
#include "../NEE-AT.hpp"
#include <algorithm>
#include "../Relax.hpp"
#include "../Shaders/RasterParams.h"

namespace
{
    constexpr auto kCompute = RHIPipelineStageBits::ComputeShader;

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

    void BindDirectCasters(RasterFeatureContext const& ctx, PassHandle pass, Renderer* renderer,
                           ResourceHandle materialSampler)
    {
        // Receiver lightmap flags still use instances even when traversal is disabled.
        renderer->BindBufferStorageRead(pass, ctx.instanceBuffer, kCompute, "instances");
        if (ctx.cfg->rasterShadowCasters == RasterShadowCasters::SkipTraversal) return;
        renderer->BindAccelerationStructureSRV(pass, ctx.tlas, kCompute, "scene");
        if (materialSampler == kInvalidHandle) return;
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

RasterDirectSamples BuildRasterDirect(RasterFeatureContext const& ctx, RendererResources const& gpu,
                                      ResourceHandle lutSampler, bool reconstructDirect)
{
    auto* r = ctx.renderer;
    auto* textures = ctx.gpu->GetTexture2DPool();
    const auto casters = ctx.cfg->rasterShadowCasters;
    const bool readOpacity = casters == RasterShadowCasters::Full || casters == RasterShadowCasters::CutoutOnly;
    auto materialSampler = readOpacity ? r->CreateSampler(MakeTextureSamplerDesc(*ctx.cfg)) : kInvalidHandle;
    auto extent = RasterLightingExtent(ctx.extent, ctx.cfg->rasterShadowScalePercent);
    const auto directSamples = ctx.cfg->EffectiveRasterLocalLightSamples();
    RHITextureDesc desc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage |
                                RHITextureUsageBits::TransferSource,
                        .extent = {extent.x, extent.y, 1}, .format = kRasterSignalFormat};
    RasterDirectSamples direct{r->CreateResource("RT direct diffuse and distance", desc),
                               r->CreateResource("RT direct specular and visibility", desc), extent};
    // STBN and DIRECT specular demodulation use the texture table independently of opacity.
    const bool bindTextures = readOpacity || directSamples || reconstructDirect;
    if (reconstructDirect)
    {
        direct.observedDiffuse = r->CreateResource("Direct diffuse observations", desc);
        direct.observedSpecular = r->CreateResource("Direct specular observations", desc);
    }
    LightFeedback feedback = directSamples ? LightFeedback(r, extent, ctx.cfg->rasterNEEAT) : LightFeedback{};
    if (feedback.enabled) direct.neeATFeedback = feedback.samples;
    using Option = RasterDirectOptionsBits;
    uint32_t options = directSamples;
    if (ctx.cfg->rasterLightSampler == LightSampler::Uniform) options |= to_integer(Option::Uniform);
    if (ctx.cfg->rasterLightSTBN) options |= to_integer(Option::STBN);
    if (ctx.cfg->viewFlags & ViewFlagsBits::ForceRasterHardShadows) options |= to_integer(Option::HardShadows);
    if (feedback.enabled)
    {
        options |= to_integer(Option::NEEAT);
        if (ctx.globals->neeATCandidates > 1u) options |= to_integer(Option::ResampleNEE);
    }
    direct.trace = r->CreatePass("Raster RT direct lighting", RHIDeviceQueueType::Compute, 1,
        [=](PassHandle pass, Renderer* renderer)
        {
            constexpr const char* suffix[]{"", "_Cutout", "_Opaque", "_Force", "_Skip"};
            auto shader = renderer->GetApplication()->ResolveRelativePathBase(
                Format("Data/Shaders/ECSRasterDirect{}{}{}.spv", directSamples ? "_BVH" : "",
                       reconstructDirect ? "_Observations" : "", suffix[uint32_t(casters)]));
            if (directSamples)
            {
                renderer->BindShader(pass, RHIShaderStageBits::Compute, "main", shader, AsBytes(AsSpan(options)));
                feedback.Bind(renderer, pass, false);
                renderer->BindBufferStorageRead(pass, gpu.lightBVHBitmaskBuffer, kCompute, "lightBVHBitmasks");
                renderer->BindBufferStorageRead(pass, gpu.lightBVHNodeBuffer, kCompute, "lightBVHNodes");
                renderer->BindBufferStorageRead(pass, gpu.lightBVHLightIndexBuffer, kCompute, "lightBVHLightIndices");
            }
            else
                renderer->BindShader(pass, RHIShaderStageBits::Compute, "main", shader);
            RHITextureViewDesc color{.format = kRasterSignalFormat, .range = RHITextureSubresourceRange::Create()};
            if (reconstructDirect)
            {
                renderer->BindTextureUAV(pass, direct.observedDiffuse, "observedDiffuse", kCompute, color);
                renderer->BindTextureUAV(pass, direct.observedSpecular, "observedSpecular", kCompute, color);
            }
            BindSurface(ctx, pass, renderer);
            renderer->BindTextureSRV(pass, ctx.instanceID, "instanceID", kCompute,
                                     {.format = RHIResourceFormat::R32Uint, .range = RHITextureSubresourceRange::Create()});
            BindDirectCasters(ctx, pass, renderer, materialSampler);
            if (reconstructDirect) renderer->BindTextureSampler(pass, lutSampler, "gLutSampler");
            if (bindTextures) renderer->BindDescriptorSetRead(pass, "gTextures2D", textures->GetDescriptorSetLayout());
            renderer->BindTextureUAV(pass, direct.diffuse, "diffuseOutput", kCompute, color);
            renderer->BindTextureUAV(pass, direct.specular, "specularOutput", kCompute, color);
        },
        [=](PassHandle pass, Renderer* renderer, RHICommandList* cmd) mutable
        {
            renderer->CmdSetPipeline(pass, cmd);
            if (directSamples) feedback.Begin(renderer, pass, cmd, false, *ctx.globals, gpu.scene->GetLocalLightCount());
            if (bindTextures) renderer->CmdBindDescriptorSet(pass, cmd, "gTextures2D", textures->GetDescriptorSet());
            renderer->CmdDispatch(pass, cmd, {extent.x, extent.y, 1});
        });
    feedback.Reduce(r, ctx.globals, RHIDeviceQueueType::Compute);
    return direct;
}

void BuildRasterScreenLighting(RasterFeatureContext& ctx, ResourceHandle environmentSpecular,
                               RasterDirectSamples direct, RasterDirectOutput filtered,
                               bool diffuseEnabled, bool specularEnabled, bool denoise,
                               ResourceHandle motionVectors, ResourceHandle lutSampler, ResourceHandle* sceneColor,
                               Froxel::Field fog)
{
    auto* r = ctx.renderer;
    auto* textures = ctx.gpu->GetTexture2DPool();
    const bool hasGI = diffuseEnabled || specularEnabled;
    const bool reconstructed = filtered.diffuse != kInvalidHandle;
    // DIRECT filters both direct lobes independently of any screen-space signals.
    const bool singleSignal = reconstructed && denoise && (diffuseEnabled != specularEnabled);
    const auto giExtent = hasGI ? RasterLightingExtent(ctx.extent, ctx.cfg->rasterGIScalePercent) :
                          reconstructed ? ctx.extent : direct.extent;
    const RHIExtent2D signalExtent = reconstructed ? giExtent :
        RHIExtent2D{std::max(direct.extent.x, giExtent.x), std::max(direct.extent.y, giExtent.y)};
    const bool scaled = signalExtent != ctx.extent;
    // A full-resolution raw pair has no consumer between packing and composition.
    const bool packDirect = !hasGI && !denoise && !reconstructed && !scaled && direct.diffuse != kInvalidHandle;
    const bool withFog = fog.params.grid.width != 0;
    auto create = [&](StringView name, RHIResourceFormat format, RHIExtent2D extent, RHITextureUsage extra = {})
    {
        return r->CreateResource(
            name,
            RHITextureDesc{.usage = RHITextureUsageBits::SampledImage | RHITextureUsageBits::StorageImage | extra,
                           .extent = {extent.x, extent.y, 1},
                           .format = format});
    };
    RHITextureViewDesc const color{.format = ctx.aovFormat, .range = RHITextureSubresourceRange::Create()};
    RHITextureViewDesc const signal{.format = kRasterSignalFormat, .range = color.range};
    constexpr auto motionFormat = RHIResourceFormat::R16G16SignedFloat;
    RelaxGuides guides;
    RendererOutputs signals{};
    signals.extent = signalExtent;
    if (denoise)
    {
        guides.normalRoughness = create("Raster RELAX normal and roughness", kRelaxNormalFormat, signalExtent);
        guides.linearDepth = create("Raster RELAX view depth", kRelaxDepthFormat, signalExtent);
        signals.motionVectors = scaled ? create("Raster RELAX motion", motionFormat, signalExtent) : motionVectors;
    }
    signals.aovFormat = kRasterSignalFormat;
    if (packDirect)
    {
        signals.diffuse = direct.diffuse;
        signals.specular = direct.specular;
    }
    else if (reconstructed && !hasGI)
    {
        // Only the unfused diagnostic path needs the generic compose descriptors.
        signals.diffuse = filtered.diffuse;
        signals.specular = filtered.specular;
    }
    else
    {
        if (!singleSignal || diffuseEnabled)
            signals.diffuse = create("Raster diffuse radiance and hit distance", kRasterSignalFormat, signalExtent);
        if (!singleSignal || specularEnabled)
            signals.specular = create("Raster glossy radiance and hit distance", kRasterSignalFormat, signalExtent);
    }
    using Address = RHIDeviceSampler::SamplerDesc::AddressMode;
    auto environmentSampler =
        r->CreateSampler({.addressMode = {Address::ClampToEdge, Address::ClampToEdge, Address::ClampToEdge}});
    auto* cubeTextures = ctx.gpu->GetTextureCubePool();
    auto bindSurface = [=](PassHandle pass, Renderer* renderer, ResourceHandle baseDiffuse, ResourceHandle baseSpecular)
    {
        BindSurface(ctx, pass, renderer);
        // A probe-lit base includes ambient even with deferred direct. Only SSGI/SSR read probeGI.
        bool useAO = !ctx.gpu->GetProbeVolumeCount();
        renderer->BindTextureSRV(pass, useAO ? ctx.ambientOcclusion : ctx.gbuffer0, "ambientOcclusion", kCompute,
            {.format = useAO ? ctx.ambientFormat : RHIResourceFormat::R8G8B8A8Unorm,
             .range = RHITextureSubresourceRange::Create()});
        bool useGI = ctx.probeGI != kInvalidHandle;
        renderer->BindTextureSRV(pass, useGI ? ctx.probeGI : ctx.instanceID, "probeGI", kCompute,
                                 ProbeGIView(useGI ? uint32_t(diffuseEnabled) + uint32_t(specularEnabled) : 1u));
        // The grid merge reads resolved GI signals in place of the base lighting.
        auto const& baseView = baseSpecular == ctx.specular ? color : signal;
        auto diffuseView = baseView;
        if (baseDiffuse == ctx.gbuffer2 && renderer->GetDevice()->GetCapabilities().packedHDRStorage)
            diffuseView.format = RHIResourceFormat::B10G11R11Ufloat;
        renderer->BindTextureSRV(pass, baseDiffuse, "baseDiffuse", kCompute, diffuseView);
        renderer->BindTextureSampler(pass, lutSampler, "gLutSampler");
        renderer->BindDescriptorSetRead(pass, "gTextures2D", textures->GetDescriptorSetLayout());
        renderer->BindTextureSRV(pass, baseSpecular, "baseSpecular", kCompute, baseView);
        const bool traced = direct.diffuse != kInvalidHandle;
        auto directD = reconstructed ? filtered.diffuse : direct.diffuse;
        auto directS = reconstructed ? filtered.specular : direct.specular;
        renderer->BindTextureSRV(pass, traced ? directD : ctx.diffuse, "sampledDirectDiffuse", kCompute, traced ? signal : color);
        renderer->BindTextureSRV(pass, traced ? directS : ctx.specular, "sampledDirectSpecular", kCompute, traced ? signal : color);
    };
    auto const& cfg = *ctx.cfg;
    const uint32_t directMode = reconstructed ? kRasterDirectReconstructed : direct.diffuse != kInvalidHandle ? kRasterDirectRaw : 0;
    RasterScreenSettings const settings{.diffuseEnabled = diffuseEnabled,
                                        .specularEnabled = specularEnabled,
                                        .directMode = directMode,
                                        .baseIsEmissive = ctx.diffuse == ctx.gbuffer2,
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
                           .extent = {giExtent.x, giExtent.y, 1}, .format = hitView.format, .arrayLayers = layers});
        r->CreatePass("SSR and SSGI Hi-Z trace", RHIDeviceQueueType::Graphics, 0,
            [=](PassHandle pass, Renderer* renderer)
            {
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
                renderer->CmdDispatch(pass, cmd, {giExtent.x, giExtent.y, 1});
            });
    }
    auto addResolve = [&](StringView name, uint32_t mode, RendererOutputs output,
                          ResourceHandle inputDiffuse, ResourceHandle inputSpecular, bool writeGuides)
    {
        const bool reduced = output.extent != ctx.extent;
        r->CreatePass(name,
            RHIDeviceQueueType::Graphics, 0,
            [=](PassHandle pass, Renderer* renderer)
            {
                auto shader =
                    reduced ? "Data/Shaders/ECSRasterScreenResolve_Scaled.spv" : "Data/Shaders/ECSRasterScreenResolve.spv";
                if (singleSignal)
                    shader = reduced ? "Data/Shaders/ECSRasterScreenResolve_Guides_Single_Scaled.spv"
                                     : "Data/Shaders/ECSRasterScreenResolve_Guides_Single.spv";
                else if (writeGuides)
                    shader = reduced ? "Data/Shaders/ECSRasterScreenResolve_Guides_Scaled.spv"
                                     : "Data/Shaders/ECSRasterScreenResolve_Guides.spv";
                renderer->BindShader(pass, RHIShaderStageBits::Compute, "main",
                                     renderer->GetApplication()->ResolveRelativePathBase(shader), AsBytes(AsSpan(mode)));
                bindSurface(pass, renderer, inputDiffuse, inputSpecular);
                renderer->BindPushConstant(pass, RHIShaderStageBits::Compute, 0, sizeof(RasterScreenSettings));
                renderer->BindDescriptorSetRead(pass, "gTexturesCube", cubeTextures->GetDescriptorSetLayout());
                renderer->BindBufferStorageRead(pass, ctx.reflectionProbeBuffer, kCompute, "reflectionProbes");
                renderer->BindTextureSRV(pass, hits, "hitPixels", kCompute, hitView);
                BindScreenGeometry(ctx, pass, renderer);
                if (writeGuides && reduced)
                {
                    RHITextureViewDesc const motionView{.format = motionFormat,
                                                        .range = RHITextureSubresourceRange::Create()};
                    renderer->BindTextureSRV(pass, motionVectors, "fullMotion", kCompute, motionView);
                    renderer->BindTextureUAV(pass, signals.motionVectors, "reducedMotion", kCompute, motionView);
                }
                renderer->BindTextureSampler(pass, environmentSampler, "environmentSampler");
                auto first = output.diffuse != kInvalidHandle ? output.diffuse : output.specular;
                renderer->BindTextureUAV(pass, first, "rawSignal", kCompute, signal);
                if (!singleSignal)
                    renderer->BindTextureUAV(pass, output.specular, "rawSpecular", kCompute, signal);
                if (writeGuides)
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
                renderer->CmdBindDescriptorSet(pass, cmd, "gTexturesCube", cubeTextures->GetDescriptorSet());
                renderer->CmdDispatch(pass, cmd, {output.extent.x, output.extent.y, 1});
            });
    };

    if (giExtent != signalExtent)
    {
        // Resolve stochastic hit records at their original receivers before interpolating radiance.
        RendererOutputs gi{};
        gi.extent = giExtent;
        gi.diffuse = create("Resolved screen diffuse", kRasterSignalFormat, giExtent);
        gi.specular = create("Resolved screen specular", kRasterSignalFormat, giExtent);
        addResolve("Raster screen hit lighting resolve", kRasterResolveIndirect, gi, ctx.diffuse, ctx.specular, false);
        addResolve("Merge raster lighting grids", kRasterResolveMerge, signals, gi.diffuse, gi.specular, denoise);
    }
    else if (!packDirect && (!reconstructed || hasGI))
    {
        const bool upsampleDirect = !reconstructed && direct.diffuse != kInvalidHandle && direct.extent != signalExtent;
        addResolve(hasGI ? "Raster screen hit lighting resolve" : "Pack raster direct lighting",
                   upsampleDirect ? kRasterResolveUpsampleDirect : kRasterResolveCombined,
                   signals, ctx.diffuse, ctx.specular, denoise);
    }

#if FOUNDATION_WITH_NRD
    if (denoise)
        BuildRelaxPass(r, *ctx.gpu, ctx.globals, *ctx.cfg, guides, signals, RelaxCamera::Raster);
#endif
    // Compose needs both SRVs for its common upsampler. Only enabled lobes contribute to the result.
    if (singleSignal)
    {
        if (diffuseEnabled) signals.specular = signals.diffuse;
        else signals.diffuse = signals.specular;
    }
    constexpr auto aovUsage = RHITextureUsageBits::TransferSource | RHITextureUsageBits::RenderTarget;
    auto diffuse = create("Raster composed diffuse lighting", ctx.aovFormat, ctx.extent, aovUsage);
    auto specular = create("Raster composed specular lighting", ctx.aovFormat, ctx.extent, aovUsage);
    ResourceHandle combined = kInvalidHandle;
    if (sceneColor)
    {
        combined = create("Raster scene color", ctx.aovFormat, ctx.extent, RHITextureUsageBits::TransferSource);
        *sceneColor = combined;
    }
    const uint32_t upsampling = cfg.rasterBilinearUpsampling ? kRasterUpsampleBilinear :
        !hasGI && !denoise ? kRasterUpsampleDirectBilateral : kRasterUpsampleBilateral;
    r->CreatePass(
        filtered.needsUpsample ? "DIRECT upsample and compose" : "Raster screen lighting compose",
        RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle pass, Renderer* renderer)
        {
            const bool writeColor = combined != kInvalidHandle;
            auto shader = Format("Data/Shaders/ECSRasterScreenCompose{}{}{}{}.spv",
                                 filtered.needsUpsample ? "_DIRECT" : "", writeColor ? "_Color" : "",
                                 withFog ? "_Fog" : "", scaled ? "_Scaled" : "");
            if (writeColor)
                renderer->BindTextureUAV(pass, combined, "sceneColor", kCompute, color);
            const uint32_t option = scaled ? upsampling : uint32_t(packDirect);
            renderer->BindShader(pass, RHIShaderStageBits::Compute, "main",
                                 renderer->GetApplication()->ResolveRelativePathBase(shader),
                                 filtered.needsUpsample ? Span<const char>{} : AsBytes(AsSpan(option)));
            bindSurface(pass, renderer, ctx.diffuse, ctx.specular);
            if (withFog)
                Froxel::BindField(renderer, pass, fog, kCompute);
            renderer->BindPushConstant(pass, RHIShaderStageBits::Compute, 0,
                                       sizeof(RasterScreenSettings) + (withFog ? sizeof(FroxelGrid) : 0));
            BindScreenGeometry(ctx, pass, renderer);
            if (!filtered.needsUpsample)
            {
                renderer->BindTextureSRV(pass, signals.diffuse, "diffuseSignal", kCompute, signal);
                renderer->BindTextureSRV(pass, signals.specular, "specularSignal", kCompute, signal);
                renderer->BindTextureSRV(pass, specularEnabled ? environmentSpecular : ctx.specular, "environmentSpecular",
                                         kCompute, color);
            }
            renderer->BindTextureUAV(pass, diffuse, "outputDiffuse", kCompute, color);
            renderer->BindTextureUAV(pass, specular, "outputSpecular", kCompute, color);
        },
        [=](PassHandle pass, Renderer* renderer, RHICommandList* cmd)
        {
            setConstants(pass, renderer, cmd);
            if (withFog)
                renderer->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, sizeof(RasterScreenSettings),
                                             fog.params.grid);
            renderer->CmdBindDescriptorSet(pass, cmd, "gTextures2D", textures->GetDescriptorSet());
            renderer->CmdDispatch(pass, cmd, {ctx.extent.x, ctx.extent.y, 1});
        });
    ctx.diffuse = diffuse;
    ctx.specular = specular;
}
