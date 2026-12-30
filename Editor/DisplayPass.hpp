#pragma once
#include <Renderer/Postprocess.hpp>
#include <Renderer/Rasterizer/TAA.hpp>
#include <RenderUtils/PSFullscreen.hpp>
#include "DisplayOptions.hpp"
#include "Shaders/ViewParams.h"

namespace Editor
{
    // The editor renders to a viewport texture. The standalone viewer presents the same pass directly.
    template <typename Parameters>
    void AddDisplayPass(Postprocess::FeatureContext const& stack, RendererOutputs const& out, Display const& display,
                        uint64_t const& lastTraceFrame, ResourceHandle sampler, bool probeDiagnostic,
                        Parameters parameters, bool hdrOutput = false, ResourceHandle final = kInvalidHandle,
                        RHIExtent2D size = {})
    {
        auto* r = stack.renderer;
        auto const& res = stack.resources;
        auto const& filtered = stack.outputs;
        const auto sceneColor = stack.color;
        const auto glow = stack.bloom;
        const bool matcap = display == Display::Matcap;
        const bool motionView = display == Display::MotionVectors;
        const bool denoiserView = display == Display::DirectDenoiser;
        const bool directView = display == Display::RTDirect || display == Display::RTVisibility;
        const uint32_t colorSource = probeDiagnostic ? EDITOR_PROBES : motionView ? EDITOR_MOTION :
            denoiserView ? (out.directDebug != kInvalidHandle ? EDITOR_DENOISER : EDITOR_NO_TRACE) :
            directView && out.directDiffuse == kInvalidHandle ? EDITOR_NO_TRACE :
            directView ? (display == Display::RTDirect ? EDITOR_DIRECT : EDITOR_VISIBILITY) :
            sceneColor != kInvalidHandle ? 2u :
            (filtered.diffuse != out.diffuse || filtered.specular != out.specular ? 1u : 0u);
        const uint32_t outputPQ = hdrOutput;
        const auto range = RHITextureSubresourceRange::Create();
        const auto selectionIDs = out.pickInstanceID != kInvalidHandle ? out.pickInstanceID : out.instanceID;
        auto* displayPool = matcap ? res.textures2D : res.textures3D;
        const char* displaySet = matcap ? "matcaps" : "gTextures3D";
        auto setup = [=](PassHandle p, Renderer* g)
        {
            const char* shader = matcap ? "Data/Shaders/EditorMatcap.spv" : "Data/Shaders/EditorDisplay.spv";
            g->BindShader(p, RHIShaderStageBits::Fragment, "fragMain",
                          g->GetApplication()->ResolveRelativePathBase(shader), AsBytes(AsSpan(outputPQ)));
            if (matcap)
            {
                g->BindTextureSRV(p, out.normalMetallic, "normalMetallic", RHIPipelineStageBits::FragmentShader,
                                  {.format = RHIResourceFormat::A2B10G10R10Unorm, .range = range});
                g->BindTextureSRV(p, out.baseColorRoughness, "baseColorRoughness", RHIPipelineStageBits::FragmentShader,
                                  {.format = RHIResourceFormat::R8G8B8A8Unorm, .range = range});
            }
            else
            {
                // The display shader can switch views without rebuilding the trace graph.
                // Reuse existing storage bindings for the inactive shader branch.
                auto grid = out.neeATFeedback;
                g->BindBufferStorageRead(p, grid.IsValid() ? grid.Current() : res.instanceBuffer,
                                         RHIPipelineStageBits::FragmentShader, "neeCurrent");
                g->BindBufferStorageRead(p, grid.IsValid() ? grid.Previous() : res.lightBuffer,
                                         RHIPipelineStageBits::FragmentShader, "neePrevious");
                const bool debug = out.debugOutput != kInvalidHandle;
                auto bindColor = [&](ResourceHandle handle, const char* name)
                {
                    auto format = debug ? RHIResourceFormat::R8G8B8A8Unorm : out.aovFormat;
                    if (motionView)
                    {
                        format = RHIResourceFormat::R16G16SignedFloat;
                        handle = out.motionVectors;
                    }
                    else if (denoiserView && out.directDebug != kInvalidHandle)
                    {
                        format = kRasterSignalFormat;
                        handle = out.directDebug;
                    }
                    else if (directView && out.directDiffuse != kInvalidHandle)
                    {
                        format = kRasterSignalFormat;
                        handle = handle == out.specular ? out.directSpecular : out.directDiffuse;
                    }
                    g->BindTextureSRV(p, debug ? out.debugOutput : handle, name, RHIPipelineStageBits::FragmentShader,
                                      {.format = format, .range = range});
                };
                bindColor(out.diffuse, "diffuse");
                bindColor(out.specular, "specular");
                bindColor(sceneColor != kInvalidHandle ? sceneColor : filtered.diffuse, "processedColor");
                bindColor(filtered.specular, "processedSpecular");
                bindColor(glow != kInvalidHandle ? glow : out.diffuse, "bloom");
            }
            g->BindTextureSRV(p, selectionIDs, "ids", RHIPipelineStageBits::FragmentShader,
                              {.format = RHIResourceFormat::R32Uint, .range = range});
            g->BindBufferUniform(p, out.globalUBO, RHIPipelineStageBits::FragmentShader, "globalParams");
            g->BindTextureSRV(p, out.depth, "depth", RHIPipelineStageBits::FragmentShader,
                              {.format = RHIResourceFormat::D32SignedFloat,
                               .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
            g->BindTextureSampler(p, sampler, "displaySampler");
            g->BindDescriptorSetRead(p, displaySet, displayPool->GetDescriptorSetLayout());
            g->BindPushConstant(p, RHIShaderStageBits::Fragment, 0, sizeof(DisplayPush));
        };
        const auto target = final == kInvalidHandle ? r->GetSwapchainExtent() : size;
        const uint32_t resolveExtent = out.extent.x > target.x || out.extent.y > target.y
            ? target.x | (target.y << 16) : 0;
        auto record = [parameters, displayPool, displaySet, colorSource, glow, &display, &lastTraceFrame,
                       resolveExtent, gridSize = out.neeATExtent, hasGrid = out.neeATFeedback.IsValid()]
                      (PassHandle p, Renderer* g, RHICommandList* cmd)
        {
            g->CmdBindDescriptorSet(p, cmd, displaySet, displayPool->GetDescriptorSet());
            DisplayPush pc = parameters(colorSource, glow != kInvalidHandle);
            if (IsNEEATDisplay(display))
            {
                pc.colorSource = !hasGrid ? EDITOR_NO_TRACE :
                    display == Display::NEEATCoverage ? EDITOR_NEE_COVERAGE :
                    display == Display::NEEATLight ? EDITOR_NEE_LIGHT : EDITOR_NEE_SHARE;
                // The history buffers keep rotating while progressive tracing is paused.
                pc.diagnostic = uint32_t((g->GetFrame() - lastTraceFrame) & 1u);
                pc.packedExtent = gridSize.x | (gridSize.y << 16);
            }
            else
                pc.packedExtent = resolveExtent;
            g->CmdSetPushConstant(p, cmd, RHIShaderStageBits::Fragment, 0, pc);
        };
        if (final == kInvalidHandle)
            RenderUtils::createPSFullscreenPass(r, "Viewport display", setup, record);
        else
            RenderUtils::createPSFullscreenPassRTV(r, "Viewport display", final,
                {.format = Postprocess::GetPostprocessOutputFormat(hdrOutput), .range = range}, size, setup, record);
    }

    inline float2 RasterJitter(uint32_t frame, RHIExtent2D extent, TAAConfig const& taa,
                               RendererConfig const& config, bool rayQueries, bool lightmapped = false)
    {
        auto halton = [](uint32_t n, uint32_t base)
        {
            float v = 0, weight = 1;
            for (; n; n /= base)
            {
                weight /= float(base);
                v += float(n % base) * weight;
            }
            return v;
        };
        uint32_t index = frame % taa.sampleCount + 1;
        float2 sampleOffset = (float2(halton(index, 2), halton(index, 3)) - .5f) * taa.jitterSpread;
        // RELAX accepts samples within half a pixel of the center on each axis.
        const bool screenTrace = config.UsesRasterReflections() || config.UsesRasterIndirect(lightmapped);
        const bool rtShadows = (config.viewFlags & ViewFlagsBits::EnableRasterRTShadows) && rayQueries;
        const auto mode = config.EffectiveRasterDenoiser(screenTrace, FOUNDATION_WITH_NRD);
        if (FOUNDATION_WITH_NRD && mode != RasterDenoiser::Raw &&
            (screenTrace || (rtShadows && mode == RasterDenoiser::RELAX)))
            sampleOffset = glm::clamp(sampleOffset, -.5f, .5f);
        return sampleOffset * 2.f / float2(extent.x, extent.y);
    }
} // namespace Editor
