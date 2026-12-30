#define SDL_MAIN_HANDLED
#define FOUNDATION_EXAMPLES_IMPLEMENTATION
#include "GltfViewer.hpp"
#include <Editor/LightingQuality.hpp>
#include <bit>

using Editor::Display;
using enum RendererKind;
using enum ViewFlagsBits;

namespace
{
    struct Property
    {
        explicit Property(const char* label, float fraction = .45f)
        {
            ImGui::PushID(label);
            float width = ImGui::GetContentRegionAvail().x;
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(label);
            ImGui::SameLine(ImGui::GetStyle().WindowPadding.x + fraction * width);
            ImGui::SetNextItemWidth(-1);
        }
        ~Property() { ImGui::PopID(); }
    };

    template<typename T, size_t N>
    bool Combo(const char* label, T& value, const char* const (&names)[N], float fraction = .45f)
    {
        Property row(label, fraction);
        int i = int(value);
        if (!ImGui::Combo("##value", &i, names, int(N)))
            return false;
        value = T(i);
        return true;
    }

    template<typename T, typename Entries>
    bool Menu(const char* label, T& value, Entries const& entries, float fraction = .28f)
    {
        Property row(label, fraction);
        auto name = [](auto& entry)
        {
            if constexpr (requires { entry.name; })
                return entry.name;
            else
                return entry.label;
        };
        bool changed = false;
        if (ImGui::BeginCombo("##value", name(entries[int(value)]), ImGuiComboFlags_HeightLarge))
        {
            for (int i = 0; i < int(std::size(entries)); ++i)
            {
                auto& entry = entries[i];
                if (ImGui::Selectable(name(entry), i == int(value)) && i != int(value))
                {
                    value = T(i);
                    changed = true;
                }
                if constexpr (requires { entry.hint; })
                    ImGui::SetItemTooltip("%s", entry.hint);
                if (i == int(value))
                    ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        if (ImGui::CalcTextSize(name(entries[int(value)])).x + ImGui::GetFrameHeight() > ImGui::GetItemRectSize().x)
            ImGui::SetItemTooltip("%s", name(entries[int(value)]));
        return changed;
    }

    bool Slider(const char* label, float& value, float lo, float hi, const char* format = "%.3f", bool log = false)
    {
        Property row(label);
        return ImGui::SliderFloat("##value", &value, lo, hi, format,
            ImGuiSliderFlags_AlwaysClamp | (log ? ImGuiSliderFlags_Logarithmic : 0));
    }

    bool Slider(const char* label, uint32_t& value, uint32_t lo, uint32_t hi, const char* format = "%u")
    {
        Property row(label);
        return ImGui::SliderScalar("##value", ImGuiDataType_U32, &value, &lo, &hi, format, ImGuiSliderFlags_AlwaysClamp);
    }

    // Values captured at graph setup are committed once per drag.
    template<typename T, typename... Args>
    bool GraphSlider(const char* label, T& value, Args... args)
    {
        Slider(label, value, args...);
        return ImGui::IsItemDeactivatedAfterEdit();
    }

    bool Section(const char* label, bool open = false)
    {
        return ImGui::CollapsingHeader(label, open ? ImGuiTreeNodeFlags_DefaultOpen : 0);
    }

    void Hint(const char* text)
    {
        if (!text) return;
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("%s", text);
        ImGui::PopStyleColor();
    }

    bool Flag(const char* label, auto& flags, auto bit)
    {
        return ImGui::CheckboxFlags(label, &flags.value, to_integer(bit));
    }
}

bool GltfViewer::Draw(FExampleOrbitCamera& camera, RHIDeviceCapabilities const& caps, GPUScene& gpu)
{
    if (!visible)
        return false;
    auto& io = ImGui::GetIO();
    const float em = ImGui::GetFontSize();
    const ImVec2 maxSize{std::max(160.f, io.DisplaySize.x - 24), std::max(120.f, io.DisplaySize.y - 24)};
    ImGui::SetNextWindowPos({12, 12}, ImGuiCond_Once);
    ImGui::SetNextWindowSize({22 * em, std::min(37.f * em, maxSize.y)}, ImGuiCond_Once);
    ImGui::SetNextWindowSizeConstraints({std::min(20.f * em, maxSize.x), std::min(19.f * em, maxSize.y)}, maxSize);
    if (!ImGui::Begin("Renderer", nullptr, ImGuiWindowFlags_NoDocking))
    {
        ImGui::End();
        return false;
    }

    auto supported = [&](Display mode)
    {
        return Editor::SupportsDisplay(pipeline, config, mode, caps.raytracingInline);
    };
    {
        Property row("Engine", .28f);
        if (ImGui::BeginCombo("##engine", EngineName()))
        {
            for (int i = 0; i < IM_ARRAYSIZE(Editor::pipelineNames); ++i)
            {
                const bool raster = RendererKind(i) == Raster;
                const bool available = raster ? caps.meshShaders : caps.raytracingInline;
                ImGui::BeginDisabled(!available);
                if (ImGui::Selectable(Editor::pipelineNames[i], int(pipeline) == i) && int(pipeline) != i)
                {
                    engineOutputs[int(pipeline)] = display;
                    pipeline = RendererKind(i);
                    projection = SupportedCameraProjection(pipeline, projection);
                    display = supported(engineOutputs[i]) ? engineOutputs[i] : Display::Rendered;
                    rebuild = true;
                }
                ImGui::EndDisabled();
                if (!available)
                    ImGui::SetItemTooltip("%s", raster ? "Requires mesh shaders" : "Requires hardware ray queries");
            }
            ImGui::EndCombo();
        }
    }
    const bool probes = pipeline == Raster && gpu.GetProbeVolumeCount();
    {
        Property row("Output", .28f);
        if (ImGui::BeginCombo("##output", Editor::outputs[int(display)].name, ImGuiComboFlags_HeightLarge))
        {
            for (int i = 0; i < int(Display::Count); ++i)
            {
                auto mode = Display(i);
                if (!supported(mode)) continue;
                auto& item = Editor::outputs[i];
                if (ImGui::Selectable(item.name, mode == display) && mode != display)
                {
                    // PT lighting views are different reads of the same accumulated radiance.
                    rebuild |= pipeline == Raster || !Editor::UsesLighting(mode) || !Editor::UsesLighting(display) ||
                               (builtFSR || (enableFSR && pipeline == Realtime));
                    display = mode;
                    config.probeDebug = 0;
                }
                if (item.hint) ImGui::SetItemTooltip("%s", item.hint);
            }
            ImGui::EndCombo();
        }
    }
    if (display == Display::VisibilityBuffer)
        rebuild |= Menu("Channel", ubo.visibilityDebug, Editor::visibilityViews);
    if (display == Display::DirectDenoiser)
        Menu("Channel", directChannel, Editor::directViews);
    if (display == Display::TextureLOD)
        reset |= Combo("Mip", ubo.textureMipDebug, {"Requested", "Resident", "Missing detail"}, .28f);
    if (display == Display::Matcap)
        rebuild |= Menu("Matcap", matcap, kMatcaps);
    if (probes && display == Display::Rendered)
        rebuild |= Combo("Probes", config.probeDebug,
                         {"Lit", "Bricks", "Validity", "Weights", "Irradiance", "Bake only", "Specular sky visibility"}, .28f);

    if (ImGui::BeginTabBar("Settings", ImGuiTabBarFlags_FittingPolicyScroll))
    {
        auto tab = [&](const char* name, auto draw)
        {
            if (!ImGui::BeginTabItem(name)) return;
            float footer = ImGui::GetFrameHeightWithSpacing() + ImGui::GetTextLineHeightWithSpacing();
            if (ImGui::BeginChild(name, {0, -footer}))
                draw();
            ImGui::EndChild();
            ImGui::EndTabItem();
        };
        tab("Render", [&]
        {
            if (display != Display::Rendered || (probes && config.probeDebug))
                Hint("Some lighting effects are bypassed in this preview.");
            {
                Property row("Render scale");
                ImGui::SliderInt("##scale", &pendingScale, 25, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp);
                if (ImGui::IsItemDeactivatedAfterEdit()) scale = pendingScale;
                if (!ImGui::IsItemActive()) pendingScale = scale;
            }
#if FOUNDATION_WITH_FSR
            if (pipeline != Progressive)
            {
                ImGui::BeginDisabled(projection == uint32_t(CameraProjection::Orthographic) || bypassPost);
                rebuild |= ImGui::Checkbox("FSR upscaling", &enableFSR);
                ImGui::EndDisabled();
            }
#endif
            if (caps.raytracingInline)
            {
                if (Slider("BLAS LOD error", blasLODError, 0.f, 100.f, "%.6f", true))
                    (void)gpu.SetStaticMeshLOD(blasLODError);
                ImGui::SetItemTooltip("Static ray geometry in object space. Zero keeps the original triangles.");
                float active;
                auto status = gpu.QueryStaticMeshLOD(active);
                if (status == GPUScene::Result::InProgress)
                    ImGui::TextDisabled("Building BLAS... Active error %.6g", active);
                else if (status != GPUScene::Result::Ready)
                    ImGui::Text("BLAS build failed. Active error %.6g", active);
            }
            if (pipeline == Raster)
                RasterSettings(caps.raytracingInline, probes);
            else
                PathTracing(caps);
        });
        tab("Light", [&] { Lighting(caps.raytracingInline, gpu.GetProbeVolumeCount() != 0); });
        tab("Material", [&] { Materials(gpu); });
        tab("Camera", [&] { Camera(camera); });
        tab("Preview", [&] { Preview(probes); });
        ImGui::EndTabBar();
    }
    if (!supported(display))
    {
        display = Display::Rendered;
        rebuild = true;
    }
    const bool resetCamera = ImGui::Button("Reset view (R)");
    ImGui::SetItemTooltip("%s", FExampleOrbitCamera::kControlsText);
#ifndef __ANDROID__
    ImGui::SameLine();
    if (ImGui::Button("Hide (H)")) visible = false;
#endif
    ImGui::TextDisabled("%.0f FPS   %u x %u", io.Framerate, config.renderExtent.x, config.renderExtent.y);
    if (pipeline == Progressive)
    {
        ImGui::SameLine();
        ImGui::TextDisabled("  %u spp%s", ubo.accumulatedFrames, tracePaused ? " (paused)" : "");
    }
    ImGui::End();
    return resetCamera;
}

void GltfViewer::RasterSettings(bool rayQueries, bool probes)
{
    auto& c = config;
    if (Section("Lighting", true))
    {
        {
            Property row("Quality");
            Editor::RasterLightingQuality(*this);
            if (!rayQueries) c.viewFlags &= ~EnableRasterRTShadows;
            if (probes) c.viewFlags &= ~EnableRasterRTScreenIndirect;
        }
        ImGui::BeginDisabled(!rayQueries);
        rebuild |= Flag("Ray-traced shadows", c.viewFlags, EnableRasterRTShadows);
        ImGui::EndDisabled();
        rebuild |= Flag("Screen-space reflections", c.viewFlags, EnableRasterRTScreenReflections);
        if (!probes)
            rebuild |= Flag("Screen-space diffuse GI", c.viewFlags, EnableRasterRTScreenIndirect);
        else
        {
            Hint("Diffuse GI uses baked probes.");
            rebuild |= ImGui::Checkbox("Probe specular occlusion", &c.probeSpecularOcclusion);
            ImGui::BeginDisabled(!rayQueries);
            rebuild |= ImGui::Checkbox("Exact probe visibility", &c.probeExactVisibility);
            ImGui::EndDisabled();
        }
        rebuild |= ImGui::Checkbox("Ambient occlusion (GTAO)", &enableGTAO);
        ImGui::BeginDisabled(builtFSR);
        rebuild |= ImGui::Checkbox("Temporal anti-aliasing (TAA)", &enableTAA);
        ImGui::EndDisabled();
        rebuild |= GraphSlider("Shadow scale", c.rasterShadowScalePercent, 1, 100, "%u%%");
        rebuild |= GraphSlider("SSR / GI scale", c.rasterGIScalePercent, 1, 100, "%u%%");
        const bool screenGI = c.UsesRasterReflections() || c.UsesRasterIndirect();
        const bool separateDirect = c.EffectiveRasterDenoiser(screenGI, FOUNDATION_WITH_NRD) == RasterDenoiser::DIRECT;
        ImGui::BeginDisabled(separateDirect && !screenGI);
        rebuild |= ImGui::Checkbox(separateDirect ? "Bilinear GI upsampling" : "Bilinear lighting upsampling",
                                  &c.rasterBilinearUpsampling);
        ImGui::EndDisabled();
    }
    if (Section("Denoising", true))
    {
        const bool screenGI = c.UsesRasterReflections() || c.UsesRasterIndirect();
        {
            Property row("Denoiser");
            rebuild |= Editor::RasterDenoiserCombo(c, screenGI);
        }
        const auto mode = c.EffectiveRasterDenoiser(screenGI, FOUNDATION_WITH_NRD);
        const bool preview = display == Display::DirectDenoiser;
        if (preview) Hint("The denoiser preview always uses DIRECT.");
        if (preview || mode != RasterDenoiser::Raw)
            rebuild |= ImGui::Checkbox("Temporal accumulation", &c.rasterDenoiseTemporal);
        if (preview || mode == RasterDenoiser::DIRECT)
        {
            rebuild |= ImGui::Checkbox("DIRECT spatial filter", &c.rasterDirectSpatial);
            rebuild |= Combo("Confidence", c.rasterDirectConfidence, {"Hybrid", "Sampling prior", "Observed moments"});
        }
    }
    if (Section("Culling and detail"))
    {
        rebuild |= Flag("Frustum culling", c.cullFlags, CullFlagsBits::Frustum);
        rebuild |= Flag("Occlusion culling", c.cullFlags, CullFlagsBits::Occlusion);
        rebuild |= Flag("Backface culling", c.cullFlags, CullFlagsBits::Backface);
        reset |= Slider("LOD threshold", ubo.lodThreshold, 1e-8f, 1, "%.7f", true);
        rebuild |= GraphSlider("Min. light energy", c.rasterMinLightTileIncidentEnergy, 0, 10, "%.5f", true);
    }
    if (Section("Transparency"))
    {
        int mode = int(c.transparency) - 1;
        if (Combo("Blend method", mode, kRasterTransparencyNames))
        {
            c.transparency = RasterTransparency(mode + 1);
            rebuild = true;
        }
        if (c.transparency == RasterTransparency::AVBOIT)
        {
            rebuild |= GraphSlider("OIT tile (px)", c.oitTileSize, 4, 128);
            rebuild |= GraphSlider("OIT slices", c.oitSlices, 1, 256);
            rebuild |= GraphSlider("OIT range (m)", c.oitRange, .01f, 1e5f, "%.2f", true);
            rebuild |= ImGui::Checkbox("Adaptive depth", &c.oitAdaptive);
            rebuild |= ImGui::Checkbox("Shade at visibility resolution", &c.oitGridShading);
            rebuild |= Combo("OIT view", c.oitView, {"Composite", "Depth remap", "Visibility", "Saturation", "Weight floor"});
        }
    }
    if (Section("Ambient occlusion"))
    {
        ImGui::BeginDisabled(!enableGTAO);
        reset |= Slider("Radius (pixels)", gtao.radiusPixels, 4, 96);
        reset |= Slider("Radius (world)", gtao.radiusWorld, .1f, 8);
        reset |= Slider("Intensity", gtao.intensity, 0, 6);
        reset |= Slider("Bias", gtao.bias, 0, .25f);
        reset |= Slider("Directions", gtao.directionCount, 1, 8);
        reset |= Slider("Steps", gtao.stepCount, 1, 16);
        ImGui::EndDisabled();
    }
    if (Section("Temporal anti-aliasing"))
    {
        ImGui::BeginDisabled(!enableTAA || builtFSR);
        reset |= Slider("History weight", taa.historyWeight, 0, .99f);
        reset |= Slider("Jitter spread", taa.jitterSpread, 0, 2);
        reset |= Slider("Jitter samples", taa.sampleCount, 2, 32);
        reset |= ImGui::Checkbox("Neighborhood clamp", &taa.neighborhoodClamp);
        ImGui::EndDisabled();
    }
}

void GltfViewer::PathTracing(RHIDeviceCapabilities const& caps)
{
    auto& c = config;
    if (Section("Light paths", true))
    {
        rebuild |= Combo("Sequence", c.ptSampler, {"PCG", "Sobol"});
        reset |= Slider("Max. bounces", ubo.ptMaxBounces, 0, 100);
        reset |= Slider("Firefly clamp", ubo.ptFireflyClamp, 1, 100, "10^%.1f");
        reset |= ImGui::Checkbox("Show analytic lights to camera", &c.ptPrimaryLightVisibility);
        ImGui::BeginDisabled(!caps.shaderExecutionReordering);
        rebuild |= ImGui::Checkbox("Shader execution reordering", &c.ptShaderExecutionReordering);
        ImGui::EndDisabled();
    }
    if (pipeline == Progressive)
    {
        if (Section("Accumulation", true))
        {
            reset |= Slider("Samples / frame", samplesPerFrame, 1, 64);
            Slider("Sample limit", sampleLimit, 0, 4096, sampleLimit ? "%u spp" : "Unlimited");
            ImGui::Checkbox("Pause tracing", &paused);
            if (ImGui::Button("Restart accumulation"))
                reset = true;
        }
        return;
    }
#if FOUNDATION_WITH_NRD
    if (Section("Denoising", true))
    {
        rebuild |= ImGui::Checkbox("Enable RELAX", &c.ptDenoise);
        ImGui::BeginDisabled(!c.ptDenoise);
        rebuild |= ImGui::Checkbox("Temporal accumulation", &c.ptDenoiseTemporal);
        rebuild |= Combo("Lighting", c.ptLightingSampling, kPTLightingSamplingNames);
        ImGui::SetItemTooltip("%s", kPTLightingSamplingNames[int(c.ptLightingSampling)]);
        ImGui::BeginDisabled(!c.ptDenoiseTemporal);
        rebuild |= GraphSlider("Diffuse history", c.ptDenoiseDiffuseHistory, 1, 64);
        rebuild |= GraphSlider("Specular history", c.ptDenoiseSpecularHistory, 1, 64);
        ImGui::EndDisabled();
        ImGui::EndDisabled();
    }
#endif
    if (Section("Radiance cache", true))
    {
        rebuild |= ImGui::Checkbox("Enable SHARC", &c.ptSharc);
        ImGui::BeginDisabled(!c.ptSharc);
        int entries = int(std::countr_zero(c.ptSharcEntries)) - 18;
        if (Combo("Cache entries", entries, {"256 K", "512 K", "1 M", "2 M", "4 M", "8 M"}))
        {
            c.ptSharcEntries = 1u << (entries + 18);
            rebuild = true;
        }
        rebuild |= GraphSlider("Scene scale", c.ptSharcSceneScale, .1f, 10000.f, "%.2f", true);
        rebuild |= GraphSlider("History frames", c.ptSharcAccumulationFrames, 1, 128);
        rebuild |= GraphSlider("Stale frames", c.ptSharcStaleFrames, 1, 255);
        rebuild |= GraphSlider("Min. roughness", c.ptSharcRoughnessThreshold, 0, 1);
        rebuild |= GraphSlider("Update divisor", c.ptSharcUpdateDownscale, 1, 16);
        ImGui::EndDisabled();
    }
}

void GltfViewer::Lighting(bool rayQueries, bool hasProbes)
{
    if (Section("Light sources", true))
    {
        if (hasProbes)
            Hint("The loaded APV uses the scene lights.");
        else
        {
            int source = int(sceneLights);
            if (Combo("Lighting", source, {"Studio", "glTF scene"}))
            {
                sceneLights = source != 0;
                updateLights = true;
            }
            if (sceneLights)
                ImGui::TextDisabled("Constant sky and %u scene lights", sceneLightCount);
            else
            {
                updateLights |= GraphSlider("Sky strength", skyStrength, 0, 10);
                updateLights |= GraphSlider("Sun strength", sunStrength, 0, 20);
                Property row("Sun direction");
                ImGui::DragFloat3("##sun", &sunDirection.x, .02f, -10, 10, "%.2f");
                if (ImGui::IsItemDeactivatedAfterEdit())
                {
                    if (dot(sunDirection, sunDirection) < 1e-8f) sunDirection = {1, -2, -1};
                    updateLights = true;
                }
            }
        }
        updateLights |= ImGui::Checkbox("Emissive triangles in light BVH", &config.ptLightBVHIncludeEmissiveClusters);
    }
    auto& c = config;
    const bool raster = pipeline == Raster;
    if (raster && Section("Shadows", true))
    {
        ImGui::BeginDisabled(!rayQueries);
        rebuild |= Flag("Sun only", c.viewFlags, RasterSunOnlyShadows);
        rebuild |= Flag("Force hard shadows", c.viewFlags, ForceRasterHardShadows);
        reset |= Slider("Shadow bias", ubo.rasterRTShadowBias, 0, .1f, "%.4f");
        ImGui::BeginDisabled(c.viewFlags & RasterSunOnlyShadows);
        {
            Property row("Direct light sampling");
            rebuild |= Editor::RasterLocalLightSamples(c.rasterLocalLightSamples);
        }
        ImGui::EndDisabled();
        ImGui::EndDisabled();
    }
    if (Section("Light sampling", true))
    {
        ImGui::BeginDisabled(raster && (!rayQueries || !c.EffectiveRasterLocalLightSamples()));
        if (raster)
        {
            Property row("Light sequence");
            rebuild |= Editor::RasterLightSequence(c.rasterLightSTBN);
        }
        auto& sampler = raster ? c.rasterLightSampler : c.lightSamplerMode;
        auto& guide = raster ? c.rasterNEEAT : c.ptNEEAT;
        rebuild |= Combo("Spatial proposal", sampler, {"Light BVH", "Uniform"});
        rebuild |= ImGui::Checkbox("NEE-AT temporal proposal", &guide);
        ImGui::BeginDisabled(!guide);
        reset |= Slider("History share", ubo.neeATHistoryShare, 0, .95f);
        reset |= Slider("Min. samples", ubo.neeATMinSamples, 1, 8);
        reset |= Slider("Weight exponent", ubo.neeATWeightExponent, 0, 2);
        const bool resampling = ubo.neeATCandidates > 1;
        if (Slider("NEE candidates", ubo.neeATCandidates, 1, 8))
        {
            rebuild |= resampling != (ubo.neeATCandidates > 1);
            reset = true;
        }
        reset |= ImGui::CheckboxFlags("Temporal tile jitter", &ubo.neeATJitter, 1u);
        reset |= ImGui::CheckboxFlags("Neighbor top-up", &ubo.neeATTopUp, 1u);
        reset |= ImGui::CheckboxFlags("Independent NEE RNG", &ubo.neeATIndependentRNG, 1u);
        reset |= ImGui::CheckboxFlags("Per-pixel feedback", &ubo.neeATDenseFeedback, 1u);
        ImGui::EndDisabled();
        ImGui::EndDisabled();
    }
    if (!raster) return;
    if (Section("Screen-space reflections"))
    {
        ImGui::BeginDisabled(!(c.viewFlags & EnableRasterRTScreenReflections));
        rebuild |= GraphSlider("Reflection gain", c.rasterReflectionStrength, 0, 1);
        rebuild |= GraphSlider("Max. roughness", c.rasterReflectionMaxRoughness, .01f, 1);
        rebuild |= GraphSlider("Ray distance", c.rasterReflectionMaxDistance, .01f, 10000, "%.2f", true);
        rebuild |= GraphSlider("Origin bias", c.rasterReflectionOriginBias, 0, .05f, "%.4f");
        rebuild |= GraphSlider("Depth tolerance", c.rasterReflectionDepthTolerance, 0, .1f, "%.4f");
        rebuild |= GraphSlider("Border fade", c.rasterReflectionScreenFade, 0, .25f);
        ImGui::EndDisabled();
    }
    if (Section("Screen-space diffuse GI"))
    {
        ImGui::PushID("SSGI");
        ImGui::BeginDisabled(!(c.viewFlags & EnableRasterRTScreenIndirect));
        rebuild |= GraphSlider("GI gain", c.rasterIndirectStrength, 0, 1);
        rebuild |= GraphSlider("Rays per pixel", c.rasterIndirectSamples, 1, 8);
        rebuild |= GraphSlider("Ray distance", c.rasterIndirectMaxDistance, .01f, 10000, "%.2f", true);
        rebuild |= GraphSlider("Origin bias", c.rasterIndirectOriginBias, 0, .05f, "%.4f");
        rebuild |= GraphSlider("Depth tolerance", c.rasterIndirectDepthTolerance, 0, .1f, "%.4f");
        rebuild |= GraphSlider("Border fade", c.rasterIndirectScreenFade, 0, .25f);
        ImGui::EndDisabled();
        ImGui::PopID();
    }
}

void GltfViewer::Materials(GPUScene& gpu)
{
    auto& c = config;
    auto& streaming = gpu.textureStreaming;
    if (Section("Shading", true))
    {
        rebuild |= ImGui::Checkbox("Energy compensation", &c.energyCompensation);
        rebuild |= Flag("White base color", c.materialFlags, MaterialFlagsBits::DbgWhiteBaseColor);
        rebuild |= Flag("Diffuse only", c.materialFlags, MaterialFlagsBits::DbgDiffuseOnly);
    }
    if (Section("Texture filtering", true))
    {
        rebuild |= ImGui::Checkbox("Anisotropic filtering", &c.textureAnisoEnable);
        ImGui::BeginDisabled(!c.textureAnisoEnable);
        rebuild |= GraphSlider("Anisotropy", c.textureAnisoLevel, 1, 16, "%.0fx");
        ImGui::EndDisabled();
        rebuild |= ImGui::Checkbox("Trilinear filtering", &c.textureTrilinear);
        ImGui::BeginDisabled(pipeline != Raster && streaming.PathTracingMip() >= 0);
        rebuild |= ImGui::Checkbox("Force mip level 0", &c.forceTextureLOD0);
        ImGui::EndDisabled();
    }
    if (Section("Texture streaming", true))
    {
        auto stats = gpu.GetTextureStreamingStats();
        ImGui::TextDisabled("%u textures   %.1f / %u MiB resident", stats.textures,
                            stats.resident / 1048576., streaming.budgetMiB);
        Slider("Budget (MiB)", streaming.budgetMiB, 1, 8192);
        Slider("Upload (MiB)", streaming.uploadMiB, 1, 64);
        ImGui::BeginDisabled(streaming.fixed);
        ImGui::Checkbox("PT mip streaming", &streaming.streamPT);
        ImGui::Checkbox("Sampler feedback", &streaming.feedback);
        {
            Property row("Detail bias");
            reset |= ImGui::SliderInt("##bias", &streaming.detailBias, -4, 4, "%d mips", ImGuiSliderFlags_AlwaysClamp);
        }
        ImGui::EndDisabled();
        reset |= ImGui::Checkbox("Fixed residency", &streaming.fixed);
        reset |= Slider("Fixed mip", streaming.fixedMip, 0, 15);
        if (!textureError.empty()) Hint(textureError.c_str());
        else if (stats.waitingForFixedMip) Hint("Loading fixed mip level...");
    }
}

void GltfViewer::Camera(FExampleOrbitCamera& camera)
{
    if (Section("Orbit camera", true))
    {
        const char* projections[] = {"Perspective", "Panoramic", "Panini", "Fisheye", "Orthographic",
                                     "Fisheye (Equisolid)"};
        {
            Property row("Projection");
            if (ImGui::BeginCombo("##projection", projections[projection]))
            {
                for (uint32_t i = 0; i < std::size(projections); ++i)
                    if (SupportedCameraProjection(pipeline, i) == i &&
                        ImGui::Selectable(projections[i], projection == i) && projection != i)
                    {
                        const auto ortho = to_integer(CameraProjection::Orthographic);
                        rebuild |= enableFSR && pipeline != Progressive && (projection == ortho || i == ortho);
                        projection = i;
                        reset = true;
                    }
                ImGui::EndCombo();
            }
        }
        float angle = degrees(camera.fovY);
        if (Slider("Vertical FOV", angle, 5, 150, "%.1f deg"))
        {
            camera.fovY = radians(angle);
            reset = true;
        }
        reset |= Slider("Near clip", camera.zNear, .0001f, 10.f, "%.4f", true);
        if (Editor::FisheyeCropped(ubo))
            Hint(Editor::fisheyeCropHint);
        Slider("Move speed", camera.moveSpeed, .01f, 1000.f, "%.2f", true);
        Slider("Exposure", ubo.camEV, -16, 16, "%.2f EV");
        Hint(FExampleOrbitCamera::kControlsText);
    }
    if (Section("Depth of field"))
    {
        if (ImGui::Checkbox("Enable depth of field", &depthOfField))
        {
            reset = true;
            rebuild |= pipeline != Progressive;
        }
        ImGui::BeginDisabled(!depthOfField);
        reset |= Slider("Focus distance", ubo.focalDistance, .001f, 10000.f, "%.3f", true);
        if (ImGui::Button("Focus on orbit center"))
        {
            ubo.focalDistance = camera.radius;
            reset = true;
        }
        reset |= Slider("Aperture radius", aperture, .0001f, 1, "%.4f", true);
        reset |= Slider("Blades", ubo.apertureBlades, 0, 16);
        reset |= Slider("Blade rotation", ubo.apertureRotation, 0, 6.283185f);
        reset |= Slider("Aperture ratio", ubo.apertureRatio, .1f, 4);
        ImGui::EndDisabled();
    }
    if (Section("Post-processing", true))
    {
        if (ImGui::Checkbox("Bypass post-processing", &bypassPost))
            rebuild |= enableFSR && pipeline != Progressive;
        ImGui::BeginDisabled(bypassPost);
        rebuild |= ImGui::Checkbox("Bloom", &enableBloom);
        if (enableBloom)
        {
            Slider("Threshold", bloom.threshold, 0, 20);
            Slider("Intensity", bloom.intensity, 0, 2);
        }
        if (pipeline != Progressive)
        {
            rebuild |= ImGui::Checkbox("Motion blur", &enableMotionBlur);
            if (enableMotionBlur)
            {
                Slider("Shutter (ms)", motionBlur.shutterMs, 0, 100);
                Slider("Max. samples", motionBlur.maxSamples, 1, 64);
            }
        }
        Slider("Vignette", look.vignetteIntensity, 0, 1);
        Slider("Smoothness", look.vignetteSmoothness, 0, 1);
        ImGui::EndDisabled();
    }
    if (Section("Color grading"))
    {
        ImGui::BeginDisabled(bypassPost);
        Slider("Temperature", temperature, Postprocess::kMinTemperature, Postprocess::kMaxTemperature, "%.0f K");
        Slider("Tint", tint, -100, 100);
        Slider("Saturation", look.saturation, 0, 2);
        Slider("Contrast", look.contrast, 0, 2);
        auto rows = transpose(channelMixer);
        for (int i = 0; i < 3; ++i)
        {
            Property row(i == 0 ? "Red" : i == 1 ? "Green" : "Blue", .24f);
            if (ImGui::DragFloat3("##mix", &rows[i].x, .01f, -2, 2, "%.2f"))
                channelMixer = transpose(rows);
        }
        if (ImGui::Button("Reset color grading"))
        {
            temperature = 6500;
            tint = 0;
            look.saturation = look.contrast = 1;
            channelMixer = mat3(1);
        }
        ImGui::EndDisabled();
    }
}

void GltfViewer::Preview(bool probes)
{
    ImGui::SeparatorText(Editor::outputs[int(display)].name);
    if (display == Display::VisibilityBuffer)
        Hint(Editor::visibilityViews[ubo.visibilityDebug].hint);
    else if (display == Display::DirectDenoiser)
        Hint(Editor::directViews[directChannel].hint);
    else if (display == Display::TextureLOD)
        Hint("Missing detail shows a one-level mip gap in yellow and four or more in red.");
    else if (display == Display::MotionVectors)
        Hint("Hue indicates motion direction. Stationary pixels are black.");
    else if (display == Display::Matcap)
        Slider("Brightness", matcapBrightness, 0, 4);
    else if (auto hint = Editor::outputs[int(display)].hint)
        Hint(hint);
    else
        Hint("Choose Output above to inspect the current renderer.");
    if (probes && (config.probeDebug == 4 || config.probeDebug == 5))
        Slider("Probe exposure", ubo.dbgProbeEV, -16, 16, "%.2f EV");
    if (pipeline == Raster && Section("Debug queues", true))
    {
        auto& queues = display == Display::VisibilityBuffer ? visibilityQueues : debugQueues;
        ImGui::BeginDisabled(display == Display::Rendered && !config.probeDebug);
        auto queue = [&](const char* name, RasterQueue type)
        {
            const auto bit = RasterQueueBit(type);
            ImGui::BeginDisabled(queues == bit);
            rebuild |= ImGui::CheckboxFlags(name, &queues, bit);
            ImGui::EndDisabled();
        };
        queue("Opaque", RasterQueue::Opaque);
        queue("Transparency", RasterQueue::Transparency);
        queue("Transmission", RasterQueue::Transmission);
        ImGui::EndDisabled();
    }
    if (Section("Display", true))
    {
        rebuild |= Menu("View LUT", lut, kViewLUTsSdr);
        ImGui::Checkbox("Encode debug views as sRGB", &encodeDebugSrgb);
        ImGui::Checkbox("Ground grid", &grid);
        if (grid)
        {
            Property row("Grid color", .28f);
            ImGui::ColorEdit4("##grid", &gridColor.x);
        }
    }
}
