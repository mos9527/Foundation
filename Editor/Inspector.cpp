#include <Fonts/PlexSansIcon.h>
#include <Renderer/Froxel/Grid.hpp>
#include <glm/gtc/color_space.hpp>
#include <imgui_internal.h>
#include "LightingQuality.hpp"
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    static void ShapeKeyControls(Workspace& w, Node& node)
    {
        ImGui::PushID("shapeKeys");
        static ImGuiTextFilter filter;
        auto reset = [&](ShapeKey& key)
        {
            if (w.game)
                key.overrideWeight.reset();
            else
                key.weight = key.initial;
        };
        if (ImGui::Button(w.game ? "Release all" : "Reset all"))
        {
            for (auto& key : node.shapeKeys)
                reset(key);
            w.Edited("Reset Shape Keys", Fields(Section::Nodes));
        }
        ImGui::SameLine();
        filter.Draw("##filter", -1);
        ImGui::SetItemTooltip("Filter shape keys by name");
        if (ImGui::BeginTable("weights", 4, ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("Shape", ImGuiTableColumnFlags_WidthStretch, 1.f);
            ImGui::TableSetupColumn(w.game ? "Override" : "Weight", ImGuiTableColumnFlags_WidthStretch, 1.4f);
            ImGui::TableSetupColumn("Live", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("-0.000").x);
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed,
                                    ImGui::CalcTextSize(w.game ? "Release" : "Reset").x + ImGui::GetStyle().FramePadding.x * 2);
            ImGui::TableHeadersRow();
            for (auto& key : node.shapeKeys)
            {
                if (!filter.PassFilter(key.name.c_str()))
                    continue;
                ImGui::PushID(&key);
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(key.name.c_str());
                ImGui::SetItemTooltip("%s  (default %.3f)", key.name.c_str(), key.initial);
                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-1);
                float weight = w.game ? key.Value() : key.weight;
                if (ImGui::SliderFloat("##weight", &weight, 0.f, 1.f) && std::isfinite(weight))
                {
                    if (w.game)
                        key.overrideWeight = weight;
                    else
                        key.weight = weight;
                    w.Edited("Edit Shape Key", Fields(Section::Nodes));
                }
                ImGui::SetItemTooltip("Ctrl-click for numeric entry, including values outside 0 to 1");
                ImGui::TableNextColumn();
                ImGui::Text("%.3f", key.Value());
                ImGui::TableNextColumn();
                ImGui::BeginDisabled(w.game ? !key.overrideWeight.has_value() : key.weight == key.initial);
                if (ImGui::SmallButton(w.game ? "Release" : "Reset"))
                {
                    reset(key);
                    w.Edited("Reset Shape Key", Fields(Section::Nodes));
                }
                ImGui::EndDisabled();
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::PopID();
    }

    bool SceneCameraCombo(CameraView& view, SceneData const& scene)
    {
        const char* preview =
            view.sceneCamera < 0 ? "Editor orbit" : scene.nodes[scene.cameras[view.sceneCamera].node].name.c_str();
        if (!ImGui::BeginCombo("##binding", preview))
            return false;
        for (int i = -1; i < int(scene.cameras.size()); ++i)
        {
            const char* name = i < 0 ? "Editor orbit" : scene.nodes[scene.cameras[i].node].name.c_str();
            ImGui::PushID(i);
            bool selected = view.sceneCamera == i;
            if (ImGui::Selectable(name, selected) && !selected)
            {
                view.BindCamera(i);
            }
            if (selected)
                ImGui::SetItemDefaultFocus();
            if (i >= 0)
                ImGui::SetItemTooltip("Scene node %d", scene.cameras[i].node);
            ImGui::PopID();
        }
        ImGui::EndCombo();
        return true;
    }

    bool PipelineCombo(CameraView& v, RHIDeviceCapabilities const& caps)
    {
        bool changed = false;
        if (ImGui::BeginCombo("##engine", pipelineNames[int(v.pipeline)]))
        {
            for (int i = 0; i < IM_ARRAYSIZE(pipelineNames); ++i)
            {
                bool raster = Pipeline(i) == Pipeline::Raster;
                bool enabled = raster ? caps.meshShaders : caps.raytracingInline;
                ImGui::BeginDisabled(!enabled);
                if (ImGui::Selectable(pipelineNames[i], int(v.pipeline) == i) && int(v.pipeline) != i)
                {
                    v.SetPipeline(Pipeline(i));
                    changed = v.rebuild = true;
                }
                if (!enabled)
                    ImGui::SetItemTooltip("%s", raster ? "Requires mesh shaders" : "Requires hardware ray queries");
                ImGui::EndDisabled();
            }
            ImGui::EndCombo();
        }
        return changed;
    }

    static void RenderScale(CameraView& v, const char* label, int& pending, uint32_t& percent)
    {
        ImGui::PushID(label);
        UI::Property(label);
        ImGui::SliderInt("##scale", &pending, 1, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp);
        if (ImGui::IsItemDeactivatedAfterEdit() && pending != int(percent))
        {
            percent = uint32_t(pending);
            v.rebuild = true;
        }
        if (!ImGui::IsItemActive())
            pending = int(percent);
        ImGui::PopID();
    }

    bool DisplayCombo(CameraView& v)
    {
        bool changed = false;
        if (ImGui::BeginCombo("##output", outputs[int(v.display)].name))
        {
            changed = DisplayChoices(v);
            ImGui::EndCombo();
        }
        if (auto hint = outputs[int(v.display)].hint)
            ImGui::SetItemTooltip("%s", hint);
        if (v.display == Display::TextureLOD)
        {
            UI::Property("Mip visualization");
            int channel = int(v.ubo.textureMipDebug);
            if (ImGui::Combo("##mipChannel", &channel, mipViews, IM_ARRAYSIZE(mipViews)))
            {
                v.ubo.textureMipDebug = channel;
                changed = v.reset = true;
            }
        }
        if (v.display == Display::DirectDenoiser)
        {
            UI::Property("Direct channel");
            auto index = v.directChannel;
            if (ImGui::BeginCombo("##directChannel", directViews[index].name))
            {
                changed |= DirectMenu(v);
                ImGui::EndCombo();
            }
            ImGui::SetItemTooltip("%s", directViews[index].hint);
        }
        if (v.display == Display::VisibilityBuffer)
        {
            UI::Property("VBuffer channel");
            const auto& channel = visibilityViews[v.ubo.visibilityDebug];
            if (ImGui::BeginCombo("##visibilityChannel", channel.name))
            {
                changed |= VisibilityMenu(v);
                ImGui::EndCombo();
            }
            ImGui::SetItemTooltip("%s", channel.hint);
        }
        if (v.pipeline == Pipeline::Raster)
        {
            UI::Property("Debug queues");
            changed |= DebugQueueFilter(v, false);
        }
        return changed;
    }

    void ResolutionCombo(CameraView& view)
    {
        ImGui::Combo("##resolution", &view.resolutionPreset,
                     [](void*, int i) { return viewportResolutions[i].label; }, nullptr, IM_ARRAYSIZE(viewportResolutions));
        ImGui::SetItemTooltip("Base resolution for %s. Preview follows the viewport in pixels.", view.name.c_str());
    }

    namespace
    {
        struct Sections
        {
            const char* query;
            bool found{}, inSection{};

            void EndSection()
            {
                if (inSection)
                {
                    ImGui::EndChild();
                    inSection = false;
                }
            }

            bool Matches(const char* name, const char* settings) const
            {
                return !*query || ImStristr(name, nullptr, query, nullptr) ||
                    ImStristr(settings, nullptr, query, nullptr);
            }

            bool Show(const char* name, const char* settings, bool initiallyOpen = true)
            {
                return ShowMatched(name, Matches(name, settings), initiallyOpen);
            }

            bool ShowMatched(const char* name, bool matches, bool initiallyOpen, bool* enabled = nullptr,
                             bool lockToggle = false)
            {
                EndSection();
                if (!matches)
                    return false;
                found = true;
                ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, UI::Pixels(4));
                ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, UI::Pixels(1));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(UI::Pixels(7), UI::Pixels(4)));
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_MenuBarBg));
                bool visible = ImGui::BeginChild(name, {0, 0},
                                                 ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY |
                                                     ImGuiChildFlags_AlwaysAutoResize,
                                                 ImGuiWindowFlags_NoScrollbar);
                ImGui::PopStyleColor();
                ImGui::PopStyleVar(3);
                inSection = true;
                if (!visible)
                    return false;
                if (enabled)
                {
                    ImGui::BeginDisabled(lockToggle);
                    ImGui::Checkbox("##enabled", enabled);
                    ImGui::EndDisabled();
                    if (lockToggle)
                        ImGui::SetItemTooltip("Autofocus controls depth of field in this view.");
                    else
                        ImGui::SetItemTooltip("%s %s", *enabled ? "Disable" : "Enable", name);
                    ImGui::SameLine();
                }
                if (*query)
                    ImGui::SetNextItemOpen(true);
                ImGui::PushStyleColor(ImGuiCol_Header, ImGui::GetStyleColorVec4(ImGuiCol_TableHeaderBg));
                bool open = ImGui::CollapsingHeader(name, initiallyOpen ? ImGuiTreeNodeFlags_DefaultOpen : 0);
                ImGui::PopStyleColor();
                return open;
            }
        };

        bool UIntSlider(const char* id, uint32_t& value, uint32_t low, uint32_t high)
        {
            return ImGui::SliderScalar(id, ImGuiDataType_U32, &value, &low, &high, "%u", ImGuiSliderFlags_AlwaysClamp);
        }

        bool FloatProperty(const char* name, float& value, float lo, float hi, const char* format = "%.2f",
                           ImGuiSliderFlags flags = 0)
        {
            ImGui::PushID(name);
            UI::Property(name);
            bool changed = ImGui::SliderFloat("##value", &value, lo, hi, format, flags | ImGuiSliderFlags_AlwaysClamp);
            ImGui::PopID();
            return changed;
        }
        bool UIntProperty(const char* name, uint32_t& value, uint32_t lo, uint32_t hi)
        {
            ImGui::PushID(name);
            UI::Property(name);
            bool changed = UIntSlider("##value", value, lo, hi);
            ImGui::PopID();
            return changed;
        }

        static void SpatialProposal(CameraView& view, LightSampler& spatial)
        {
            UI::Property("Spatial proposal");
            int sampler = int(spatial);
            if (ImGui::Combo("##spatialProposal", &sampler, "Light BVH\0Uniform\0"))
            {
                spatial = LightSampler(sampler);
                view.rebuild = true;
            }
        }

        static void LightProposals(CameraView& view, LightSampler& spatial, bool& temporal)
        {
            SpatialProposal(view, spatial);
            if (view.pipeline == Pipeline::Raster)
                ImGui::SetItemTooltip("Also selects the local light proposal for the fog Light sampler.");
            UI::Property("Temporal proposal");
            int mode = int(temporal);
            if (ImGui::Combo("##temporalProposal", &mode, "Uniform\0NEE-AT\0"))
            {
                temporal = mode != 0;
                view.rebuild = true;
            }
            ImGui::SetItemTooltip("Uniform leaves the spatial proposal unchanged. NEE-AT mixes in "
                                  "previous-frame light contributions at the primary surface.");
            if (!temporal) return;

            auto& u = view.ubo;
            float percent = 100.f * u.neeATHistoryShare;
            if (FloatProperty("History share", percent, 0.f, 95.f, "%.0f%%"))
            {
                u.neeATHistoryShare = percent * .01f;
                view.reset = true;
            }
            ImGui::SetItemTooltip("Chance of selecting a light from valid feedback. At least 5%% stays spatial. "
                                  "These controls are shared by raster and both path tracers.");
            view.reset |= UIntProperty("Min valid samples", u.neeATMinSamples, 1, 8);
            ImGui::SetItemTooltip("Use only the spatial proposal when fewer than this many of the tile's 8 samples contributed.");
            view.reset |= FloatProperty("Weight exponent", u.neeATWeightExponent, 0.f, 2.f);
            ImGui::SetItemTooltip("Raise each positive contribution to this power. 0 counts occurrences, "
                                  "1 uses luminance, higher values favor bright samples.");
            auto toggle = [&](const char* label, uint32_t& value, const char* hint)
            {
                bool enabled = value != 0;
                if (ImGui::Checkbox(label, &enabled))
                {
                    value = enabled;
                    view.reset = true;
                }
                ImGui::SetItemTooltip("%s", hint);
            };
            toggle("Temporal tile jitter", u.neeATJitter, "Shift the 8x8 feedback grid each frame with an R2 sequence.");
            toggle("Neighbor top-up", u.neeATTopUp, "Add 64 random observations from a 32x32 neighborhood per tile.");
            toggle("Independent NEE RNG", u.neeATIndependentRNG,
                   "Use a separate PCG stream for primary light samples, including jitter within STBN ranks.");
            toggle("Per-pixel feedback", u.neeATDenseFeedback,
                   "Use all shaded pixels and progressive subsamples instead of one observation per 4x2 stratum.");
            const bool resampling = u.neeATCandidates > 1;
            if (UIntProperty("NEE candidates", u.neeATCandidates, 1, 8))
            {
                view.rebuild |= resampling != (u.neeATCandidates > 1);
                view.reset = true;
            }
            ImGui::SetItemTooltip("Resample candidates for each visibility sample. "
                                  "More candidates cost additional light sampling work.");
        }

        bool PresetStepper(const char* name, uint32_t& value, Span<const uint32_t> presets, const char* format)
        {
            UI::Property(name);
            ImGui::PushID(name);
            auto previous = std::lower_bound(presets.begin(), presets.end(), value);
            auto next = std::upper_bound(presets.begin(), presets.end(), value);
            bool changed = false;
            ImGui::BeginDisabled(previous == presets.begin());
            if (ImGui::ArrowButton("Previous", ImGuiDir_Left))
            {
                value = *std::prev(previous);
                changed = true;
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(next == presets.end());
            if (ImGui::ArrowButton("Next", ImGuiDir_Right))
            {
                value = *next;
                changed = true;
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (value)
                ImGui::Text(format, value);
            else
                ImGui::TextUnformatted("Off");
            ImGui::PopID();
            return changed;
        }

        template <typename Flags, typename Bit>
        bool Flag(const char* label, Flags& flags, Bit bit)
        {
            auto mask = to_integer(bit);
            bool enabled = bool(flags & mask);
            if (!ImGui::Checkbox(label, &enabled))
                return false;
            if (enabled)
                flags |= mask;
            else
                flags &= ~mask;
            return true;
        }

        constexpr const char* lensSearch =
            "depth of field DoF physical camera lens F-stop sensor focus distance plane guide aperture blades rotation ratio";

        bool LensControls(Workspace& w, PhysicalLens& lens, CameraView const& view, bool automatic)
        {
            ImGui::BeginDisabled(!lens.dof && !automatic);
            ImGui::BeginGroup();
            bool changed = FloatProperty("F-stop", lens.fstop, .1f, 128);
            changed |= FloatProperty("Sensor height (mm)", lens.sensor, 1, 100);
            if (automatic)
            {
                UI::Property("Focus distance (m)");
                ImGui::TextDisabled("%.3f (auto)", view.AutofocusDistance().value_or(lens.focus));
            }
            else
                changed |= FloatProperty("Focus distance (m)", lens.focus, .1f, 1000, "%.3f", ImGuiSliderFlags_Logarithmic);
            changed |= UIntProperty("Aperture blades", lens.blades, 0, 16);
            UI::Property("Rotation");
            changed |= ImGui::SliderAngle("##blades", &lens.bladeRotation);
            changed |= FloatProperty("Aperture ratio", lens.apertureRatio, .01f, 16);
            ImGui::EndGroup();
            if (ImGui::IsItemActive())
                w.editingLens = &lens;
            ImGui::EndDisabled();
            return changed;
        }

        bool PhysicalLensProperties(Workspace& w, PhysicalLens& lens, CameraView const& view, int camera)
        {
            bool automatic = camera == view.sceneCamera && view.AutoFocusActive(*w.scene);
            bool enabled = automatic || lens.dof;
            ImGui::BeginDisabled(automatic);
            bool changed = ImGui::Checkbox("Enable depth of field", &enabled);
            if (changed)
                lens.dof = enabled;
            ImGui::EndDisabled();
            changed |= LensControls(w, lens, view, automatic);
            return changed;
        }

        void ExposureCompensationProperty(CameraView& v)
        {
            UI::Property("Compensation (EV)");
            if (ImGui::InputFloat("##compensation", &v.exposureOffset, 1.f / 3.f, 1.f, "%+.2f"))
                v.exposureOffset = std::clamp(v.exposureOffset, -12.f, 12.f);
            ImGui::SetItemTooltip("Adjust exposure in thirds of a stop. +1 EV doubles the scene-linear brightness.");
        }

        void AutomaticCameraProperties(Workspace& w, CameraView& v)
        {
            auto const& scene = *w.scene;
            ImGui::Checkbox("Auto exposure", &v.meter.autoExposure);
            ImGui::SetItemTooltip("Meter scene luminance against 18%% gray and drive this view's exposure.");
            if (v.meter.autoExposure)
            {
                FloatProperty("Adaptation time", v.adaptationHalfLife, 0.f, 5.f, "%.2f s");
                ImGui::SetItemTooltip("Time to close half the exposure difference. Zero adapts immediately.");
                if (v.AutoExposureActive())
                {
                    ExposureCompensationProperty(v);
                    ImGui::TextDisabled("Exposure %+.2f EV", v.metered.exposure.value_or(scene.exposure) + v.exposureOffset);
                }
            }
            const bool supportsFocus = v.SupportsAutoFocus(scene);
            ImGui::BeginDisabled(!supportsFocus);
            ImGui::Checkbox("Autofocus", &v.meter.autoFocus);
            ImGui::SetItemTooltip("Drag the ring in the viewport to focus on a surface.");
            if (v.meter.autoFocus)
            {
                UI::Property("Focus bias");
                ImGui::DragFloat("##focusBias", &v.focusBias, .01f, 0.f, 0.f, "%+.3f m");
                ImGui::SetItemTooltip("Negative focuses closer to the camera. Positive focuses beyond the picked surface.");
                if (ImGui::IsItemActive() && v.AutoFocusActive(scene))
                    w.editingLens = v.sceneCamera >= 0 ? &scene.cameras[v.sceneCamera].lens : &v.lens;
            }
            ImGui::EndDisabled();
            if (!supportsFocus)
                ImGui::TextDisabled("Progressive autofocus requires a perspective camera.");
            if (auto focus = v.AutofocusDistance(); v.AutoFocusActive(scene) && focus)
                ImGui::TextDisabled("Focus %.3f m", *focus);
            ImGui::Checkbox("Luminance histogram", &v.meter.histogram);
            ImGui::SetItemTooltip("Show scene luminance before exposure. Zero EV marks 18%% gray.");
        }

        void ColorManagementProperties(Workspace& w, CameraView& v)
        {
            bool hdr = w.HDROutput();
            ImGui::BeginDisabled(!w.hdrAvailable);
            if (ImGui::Checkbox("HDR display output", &hdr))
            {
                w.hdrPreference = hdr;
                w.refreshDisplay = true;
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
            {
                ImGui::BeginTooltip();
                ImGui::TextUnformatted("Switch all Editor and Game views between SDR and HDR10 (PQ).");
                auto props = SDL_GetWindowProperties(w.window);
                if (!w.hdrAvailable)
                    ImGui::TextUnformatted("Enable system HDR on a display that supports HDR10.");
                else if (SDL_HasProperty(props, SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT))
                    ImGui::Text("HDR headroom: %.2fx SDR white",
                                SDL_GetFloatProperty(props, SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT, 1.f));
                ImGui::EndTooltip();
            }

            auto looks = EnumerateViewLUTEntries(hdr ? ViewLUTDomain::HDR : ViewLUTDomain::SDR);
            int& selected = hdr ? v.hdrViewLUT : v.sdrViewLUT;
            UI::Property("View transform");
            if (ImGui::BeginCombo("##look", looks[selected].label))
            {
                for (int i = 0; i < int(looks.size()); ++i)
                    if (ImGui::Selectable(looks[i].label, selected == i) && i != selected)
                    {
                        selected = i;
                        v.rebuild = true;
                    }
                ImGui::EndCombo();
            }
            if (!v.AutoExposureActive())
                ExposureCompensationProperty(v);
        }

        void ColorGradingProperties(CameraView& v)
        {
            auto& grading = v.grading;
            ImGui::SeparatorText("White balance");
            FloatProperty("Temperature", grading.temperature, Postprocess::kMinTemperature, Postprocess::kMaxTemperature, "%.0f K");
            ImGui::SetItemTooltip("Lower values cool the image. Higher values warm it. Neutral is 6500 K.");
            FloatProperty("Tint", grading.tint, -100.f, 100.f, "%+.1f");
            ImGui::SetItemTooltip("Green at negative values, magenta at positive values.");
            ImGui::Separator();
            FloatProperty("Saturation", grading.saturation, 0, 2);
            FloatProperty("Contrast", grading.contrast, .25f, 2);
            ImGui::SeparatorText("Channel mixer");
            constexpr const char* channels[] = {"Red", "Green", "Blue"};
            if (ImGui::BeginTabBar("Output channel"))
            {
                for (int output = 0; output < 3; ++output)
                {
                    if (!ImGui::BeginTabItem(channels[output]))
                        continue;
                    for (int input = 0; input < 3; ++input)
                    {
                        float percent = grading.channelMixer[input][output] * 100.f;
                        if (FloatProperty(channels[input], percent, -200.f, 200.f, "%.0f%%"))
                            grading.channelMixer[input][output] = percent * .01f;
                        ImGui::SetItemTooltip("%s input contribution to the %s output.", channels[input], channels[output]);
                    }
                    ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }
            if (ImGui::Button("Reset mixer"))
                grading.channelMixer = mat3(1.f);
        }

        void PostprocessProperties(Workspace& w, CameraView& v, Sections& sections)
        {
            struct Effect
            {
                const char* name;
                const char* settings;
                bool CameraSettings::*enabled;
                bool rebuildOnToggle;
                void (*draw)(CameraView&);
            };
            static constexpr Effect effects[] = {
                {"Motion blur", "enable motion blur shutter speed max samples sample count", &CameraSettings::enableMotionBlur, true,
                 [](CameraView& v) {
                     constexpr uint32_t speeds[] = {0, 10, 13, 15, 20, 25, 30, 40, 48, 50, 60, 80, 100, 125, 160, 200,
                                                    250, 320, 400, 500, 640, 800, 1000, 1250, 1600, 2000, 2500, 3200,
                                                    4000, 5000, 6400, 8000};
                     const float minMs = 1000.f / speeds[std::size(speeds) - 1];
                     uint32_t speed = v.motionBlur.shutterMs > 0.f
                         ? uint32_t(std::round(1000.f / std::max(v.motionBlur.shutterMs, minMs))) : 0u;
                     if (PresetStepper("Shutter speed", speed, speeds, "1/%u s"))
                         v.motionBlur.shutterMs = speed ? 1000.f / float(speed) : 0.f;
                     constexpr uint32_t samples[] = {4, 8, 16, 32};
                     PresetStepper("Max samples", v.motionBlur.maxSamples, samples, "%u");
                 }},
                {"Bloom", "enable bloom threshold bloom intensity", &CameraSettings::enableBloom, true,
                 [](CameraView& v) {
                     FloatProperty("Threshold", v.bloom.threshold, 0, 16);
                     FloatProperty("Intensity", v.bloom.intensity, 0, 2);
                 }},
                {"Vignette", "enable vignette intensity vignette smoothness", &CameraSettings::enableVignette, false,
                 [](CameraView& v) {
                     FloatProperty("Intensity", v.vignetteIntensity, 0, 1);
                     ImGui::BeginDisabled(v.vignetteIntensity <= 0);
                     FloatProperty("Smoothness", v.vignetteSmoothness, .01f, 1);
                     ImGui::EndDisabled();
                 }},
                {"Color grading", "white balance temperature kelvin tint saturation contrast RGB channel mixer red green blue",
                 &CameraSettings::enableColorGrading, false, ColorGradingProperties},
            };

            const char* section = "Post-processing";
            bool showAll = sections.Matches(section, "bypass effects reload compiled shaders reload shaders");
            auto visible = [&](const Effect& effect) { return showAll || sections.Matches(effect.name, effect.settings); };
            bool showDof = showAll || sections.Matches("Depth of field", lensSearch);
            bool showMeter = showAll || sections.Matches("Automatic camera",
                "auto exposure eye adaptation time rate exposure compensation EV autofocus auto focus bias distance bias "
                "drag focus ring focus point histogram luminance metering");
            bool showEffects = std::any_of(std::begin(effects), std::end(effects), visible);
            bool showColor = showAll || sections.Matches("Color management",
                "HDR display output HDR10 SDR PQ view transform look LUT post exposure offset compensation EV");
            if (!sections.ShowMatched(section, showDof || showMeter || showEffects || showColor, false))
                return;

            ImGui::Checkbox("Bypass effects", &v.bypassPost);
            ImGui::SetItemTooltip("Compare using manual exposure, the camera lens and the same view transform.");
            Sections effectSections{sections.query};
            if (effectSections.ShowMatched("Automatic camera", showMeter, false))
                AutomaticCameraProperties(w, v);
            if (showDof)
            {
                auto& lens = v.sceneCamera >= 0 ? w.scene->cameras[v.sceneCamera].lens : v.lens;
                bool automatic = v.AutoFocusActive(*w.scene);
                bool enabled = automatic || lens.dof;
                bool open = effectSections.ShowMatched("Depth of field", true, false, &enabled, automatic);
                bool changed = !automatic && enabled != lens.dof;
                if (changed)
                    lens.dof = enabled;
                if (open)
                {
                    const char* cameraName = v.sceneCamera < 0 ? "Editor orbit"
                        : w.scene->nodes[w.scene->cameras[v.sceneCamera].node].name.c_str();
                    UI::Property("Camera");
                    ImGui::TextUnformatted(cameraName);
                    changed |= LensControls(w, lens, v, automatic);
                }
                if (changed)
                    w.CameraEdited(v.sceneCamera, &v, true);
            }
            for (const auto& effect : effects)
            {
                bool& enabled = v.*effect.enabled;
                const bool wasEnabled = enabled;
                if (effectSections.ShowMatched(effect.name, visible(effect), false, &enabled))
                {
                    ImGui::BeginDisabled(!enabled);
                    effect.draw(v);
                    ImGui::EndDisabled();
                }
                if (effect.rebuildOnToggle && enabled != wasEnabled)
                    v.rebuild = true;
            }
            if (effectSections.ShowMatched("Color management", showColor, false))
                ColorManagementProperties(w, v);
            effectSections.EndSection();
            if (ImGui::Button("Reload compiled shaders"))
                v.rebuild = true;
            ImGui::SetItemTooltip("Rebuild this view from the compiled SPIR-V files and restart its accumulation.");
        }

        void LayerLightingProperties(CameraView& v, bool inlineRT, const Sections& sections)
        {
            auto& cfg = v.config;
            const bool av = cfg.transparency == RasterTransparency::AVBOIT;
            const bool reduced = av && cfg.oitGridShading;
            const bool diagnosing = v.frontDiagnostic != RasterFrontLayer::Off;
            ImGui::SeparatorText("Layer lighting");
            if (reduced)
                ImGui::TextWrapped("Turn off Shade at visibility resolution to separate front and back layers.");
            else if (diagnosing)
                ImGui::TextWrapped("Front diagnostics use forward lighting on all layers.");
            ImGui::BeginDisabled(reduced || diagnosing);
            UI::Property("Front layer");
            int front = cfg.frontLayer == RasterFrontLayer::Full ? 1 : 0;
            if (ImGui::Combo("##frontLayer", &front, "Forward\0Temporal direct\0"))
            {
                cfg.frontLayer = front ? RasterFrontLayer::Full : RasterFrontLayer::Off;
                v.rebuild = true;
            }
            ImGui::SetItemTooltip("Forward shades the nearest lit surface in the material pass.\n"
                                  "Temporal direct computes its direct light separately and reuses previous frames.");
            UI::Property("Back layers");
            int back = int(cfg.backLayer);
            const char* lighting[]{"Forward", "Indirect only", "Unlit"};
            if (ImGui::Combo("##backLayer", &back, lighting, int(std::size(lighting))))
            {
                cfg.backLayer = RasterBackLayer(back);
                v.rebuild = true;
            }
            ImGui::SetItemTooltip("Applies behind the nearest lit surface across both transparent queues.\n"
                                  "Indirect only keeps sky and probes. Unlit keeps base color, emission and refraction.");
            ImGui::EndDisabled();

            bool canTrace = inlineRT && (cfg.viewFlags & ViewFlagsBits::EnableRasterRTShadows);
            ImGui::BeginDisabled(!canTrace);
            v.rebuild |= ImGui::Checkbox("Transmission receives RT shadows", &cfg.transmissionShadows);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Requires Ray-traced shadows under Raster lighting.\n"
                                  "Off keeps direct light and refraction. Casting and blended surfaces are unaffected.");

            if (*sections.query && sections.Matches("Diagnostics", "capture guides replay match OIT view"))
                ImGui::SetNextItemOpen(true);
            if (!ImGui::CollapsingHeader("Diagnostics##transparency")) return;
            if (av)
            {
                UI::Property("OIT view");
                int index = int(cfg.oitView);
                const char* views[]{"Composite", "Depth remap", "Visibility", "Saturation", "Weight floor"};
                if (ImGui::Combo("##oitView", &index, views, int(std::size(views))))
                {
                    cfg.oitView = uint32_t(index);
                    v.rebuild = true;
                }
            }
            ImGui::BeginDisabled(reduced);
            UI::Property("Front diagnostic");
            int debug = int(v.frontDiagnostic);
            if (ImGui::Combo("##frontDiagnostic", &debug, "Off\0Capture guides\0Replay matches\0"))
            {
                v.frontDiagnostic = RasterFrontLayer(debug);
                v.rebuild = true;
            }
            ImGui::SetItemTooltip("Temporary viewport checks. Choose Off to restore layer lighting.");
            if (v.frontDiagnostic == RasterFrontLayer::Capture)
                ImGui::TextWrapped("Records the nearest lit surface and occupied tiles for GPU timing. Check the profiler.");
            if (v.frontDiagnostic == RasterFrontLayer::Match)
                ImGui::TextWrapped("Green means one match, red means a mismatch, magenta means duplicates. Black is empty.");
            ImGui::EndDisabled();
        }

        void MainLightControl(Workspace& w)
        {
            auto& scene = *w.scene;
            auto source = scene.mainLightSource;
            bool mapped = scene.useEnvironmentMap && scene.environmentMap;
            bool split = mapped && scene.gpu->HasEnvironmentMap() && scene.environmentSun.diameter > 0;
            bool hdri = source == MainLightSource::HDRI || (source == MainLightSource::Auto && split);
            auto selected = std::ranges::find_if(scene.lights, [&](auto const& light)
            {
                if ((light.light.flags & kGSLightTypeMask) != kGSLightTypeDirectional) return false;
                return source == MainLightSource::Auto ? scene.nodes[light.node].visible : light.documentID == scene.mainLightID;
            });
            String label = hdri ? "HDRI Sun" : selected != scene.lights.end() ? scene.nodes[selected->node].name :
                           source == MainLightSource::Auto ? "None" : "Missing light";
            if (source == MainLightSource::Auto)
                label = Format("Auto / {}", label);
            ImGui::BeginDisabled(bool(w.game) || w.BakeModeLocked());
            UI::Property("Main Light");
            if (ImGui::BeginCombo("##mainLight", label.c_str(), ImGuiComboFlags_HeightLarge))
            {
                auto choose = [&](MainLightSource choice, uint64_t id = 0)
                {
                    scene.mainLightSource = choice;
                    scene.mainLightID = id;
                    if (choice == MainLightSource::HDRI && scene.environmentSunMode == EnvironmentSunMode::Off)
                        scene.environmentSunMode = EnvironmentSunMode::Auto;
                    w.environmentFailed = false;
                    w.Edited("Choose Main Light", Fields(Section::Settings));
                };
                if (ImGui::Selectable("Auto", source == MainLightSource::Auto))
                    choose(MainLightSource::Auto);
                ImGui::SetItemTooltip("Use the extracted HDRI sun if present, otherwise the first visible directional light.");
                ImGui::BeginDisabled(!mapped);
                if (ImGui::Selectable("HDRI Sun", source == MainLightSource::HDRI))
                    choose(MainLightSource::HDRI);
                ImGui::EndDisabled();
                ImGui::SetItemTooltip("Requires an HDRI in Environment. Enables sun extraction if off.");
                ImGui::SeparatorText("Scene directionals");
                for (auto const& light : scene.lights)
                {
                    if ((light.light.flags & kGSLightTypeMask) != kGSLightTypeDirectional) continue;
                    auto const& node = scene.nodes[light.node];
                    ImGui::PushID(&light);
                    ImGui::BeginDisabled(!node.visible || !light.documentID);
                    if (ImGui::Selectable(Format("{}  (#{})", node.name, light.documentID).c_str(),
                                          source == MainLightSource::SceneLight && scene.mainLightID == light.documentID))
                        choose(MainLightSource::SceneLight, light.documentID);
                    ImGui::EndDisabled();
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            ImGui::EndDisabled();
            ImGui::SetItemTooltip("Shared by Sun Only shadows and fog in all raster views. APV uses its own Sun source.");
            if (source == MainLightSource::SceneLight && (selected == scene.lights.end() || !scene.nodes[selected->node].visible))
                ImGui::TextWrapped("Main light hidden or missing. Sun Only has no light.");
            if (source == MainLightSource::HDRI)
            {
                w.environmentPreview = true;
                if (!mapped || scene.environmentSunMode == EnvironmentSunMode::Off)
                    ImGui::TextWrapped("Enable an HDRI and Sun extraction in Environment.");
                else if (!w.environmentHandles.specular.IsValid() || scene.SunSettings() != scene.publishedSunSettings)
                    ImGui::TextDisabled("Preparing the HDRI sun...");
                else if (!split)
                    ImGui::TextWrapped("No compact sun detected. Check Sun extraction in Environment.");
            }
        }

        void RenderProperties(Workspace& w, int view, Sections& sections)
        {
            auto& v = w.View(view);
            auto& cfg = v.config;
            auto& ubo = v.ubo;
            const auto& caps = w.device->GetCapabilities();
            if (sections.Matches("Render engine", pipelineNames[int(v.pipeline)]))
            {
                sections.found = true;
                UI::Property("Render engine");
                if (PipelineCombo(v, caps))
                    w.selectedPass = -1;
            }
            if (sections.Matches("Render image", "export still png hdr"))
            {
                sections.found = true;
                ImGui::BeginDisabled(!w.CanRenderImage(view));
                if (ImGui::Button("Render image"))
                    w.StartImageRender(view);
                ImGui::EndDisabled();
            }
            bool raster = v.pipeline == Pipeline::Raster, progressive = v.pipeline == Pipeline::Progressive;
            if (raster && sections.Show("Transparency", "alpha opacity blended additive transmission receives RT shadows "
                "stochastic forward reference AVBOIT front layer temporal direct back layers lighting indirect unlit "
                "diagnostics capture guides replay matches OIT view"))
            {
                UI::Property("Blend method");
                int method = int(cfg.transparency) - 1;
                if (ImGui::Combo("##rasterTransparency", &method, kRasterTransparencyNames,
                                 int(std::size(kRasterTransparencyNames))))
                {
                    cfg.transparency = RasterTransparency(method + 1);
                    v.rebuild = true;
                }
                ImGui::SetItemTooltip("Applies to Blended and Additive materials. "
                                      "Transmission uses a separate screen-space pass.");
                if (cfg.transparency == RasterTransparency::AVBOIT)
                {
                    v.rebuild |= UIntProperty("OIT tile (px)", cfg.oitTileSize, 4, 128);
                    v.rebuild |= UIntProperty("OIT slices", cfg.oitSlices, 1, 256);
                    v.rebuild |=
                        FloatProperty("OIT range (m)", cfg.oitRange, .01f, 1e5f, "%.2f", ImGuiSliderFlags_Logarithmic);
                    v.rebuild |= ImGui::Checkbox("Adaptive depth", &cfg.oitAdaptive);
                    v.rebuild |= ImGui::Checkbox("Shade at visibility resolution", &cfg.oitGridShading);
                }
                LayerLightingProperties(v, caps.raytracingInline, sections);
            }
            if (!w.scene->volumes.empty() &&
                sections.Show("Volumes",
                              progressive
                                  ? "fog shadow samples"
                                  : "froxel grid fog start range depth distribution budget culling Hi-Z temporal "
                                    "reprojection history cubic resolve marching quality view steps shadow steps render scale resolution "
                                    "fog lights light sampler local spatial proposal light BVH uniform sun only APV"))
            {
                if (progressive)
                    v.reset |= UIntProperty("Shadow samples", ubo.ptFogShadowSamples, 1, 16);
                else
                {
                    auto& grid = cfg.froxel;
                    bool const mixed = raster && (w.scene->gpu->GetRasterQueueMask() & ~RasterQueueBit(RasterQueue::Opaque));
                    if (mixed)
                        ImGui::TextUnformatted("Froxel fog for transparent layers");
                    else
                        v.rebuild |= ImGui::Checkbox("Froxel fog", &grid.enabled);
                    if (grid.enabled || mixed)
                    {
                        v.rebuild |= UIntProperty("Tile width (px)", grid.tileSize, 4, 128);
                        uint32_t minSlices = 1;
                        UI::Property("Depth slices");
                        v.rebuild |= ImGui::DragScalar("##fogSlices", ImGuiDataType_U32, &grid.slices, 1.f, &minSlices,
                                                       &caps.maxImageDimension3D, "%u", ImGuiSliderFlags_AlwaysClamp);
                        v.rebuild |= UIntProperty("Fog budget (MiB)", grid.budgetMiB, 16, 2048);
                        ImGui::SetItemTooltip("Per view, including both history slots. Tiles grow to stay within budget.");
                        v.rebuild |= FloatProperty("Depth distribution scale", grid.depthDistributionScale, 1, 1024,
                                                   "%.1f", ImGuiSliderFlags_Logarithmic);
                        ImGui::SetItemTooltip("Smaller values concentrate slices near the camera. Orthographic views stay linear.");
                        v.rebuild |= FloatProperty("Fog range (m)", grid.range, .01f, 1e5f, "%.2f",
                                                   ImGuiSliderFlags_Logarithmic);
                        float maxStart = FroxelSettings::MaxStart(grid.range);
                        grid.startDistance = std::min(grid.startDistance, maxStart);
                        v.rebuild |= FloatProperty("Fog start (m)", grid.startDistance, 0, maxStart);
                        ImGui::SetItemTooltip("Skip near fog and distribute all slices between start and range.");
                        if (v.extent.x && v.extent.y)
                        {
                            auto layout = Froxel::FogLayout(*w.device.Get(), v.extent, grid, !raster);
                            auto shape = layout.grid;
                            UI::Property("Effective grid");
                            ImGui::Text("%u x %u x %u", shape.width, shape.height, shape.slices);
                            ImGui::SetItemTooltip("%u px tile, Z scale %.2f, %u RGBA16F fields, %.1f MiB before aliasing.",
                                layout.tileSize, shape.depthScale, grid.FieldCount(!raster), double(layout.bytes) / (1u << 20));
                        }
                        v.rebuild |= ImGui::Checkbox("Cubic fog resolve", &grid.cubic);
                        ImGui::SetItemTooltip("Smooth XY with four trilinear samples at each pixel's depth.");
                        if (!grid.slab)
                        {
                            v.rebuild |= ImGui::Checkbox("Cull occluded fog", &grid.depthCull);
                            ImGui::SetItemTooltip("Skip lighting behind the farthest surface in the resolve footprint.");
                            v.rebuild |= ImGui::Checkbox("Fog temporal reprojection", &grid.temporal);
                            if (grid.temporal)
                            {
                                v.rebuild |= FloatProperty("Fog history weight", grid.historyWeight, 0, .98f);
                                v.rebuild |= UIntProperty("History miss samples", grid.historyMissSamples, 1, 4);
                                ImGui::SetItemTooltip("Lighting samples per occupied cell when history is unavailable.");
                            }
                        }
                        UI::Property("Grid view");
                        if (!FroxelViewAvailable(grid, !raster, grid.display))
                        {
                            grid.display = 0;
                            v.rebuild = true;
                        }
                        if (ImGui::BeginCombo("##froxelView", kFroxelViews[grid.display]))
                        {
                            for (uint32_t i = 0; i < std::size(kFroxelViews); ++i)
                            {
                                if (!FroxelViewAvailable(grid, !raster, i)) continue;
                                if (ImGui::Selectable(kFroxelViews[i], grid.display == i))
                                {
                                    grid.display = i;
                                    v.rebuild = true;
                                }
                            }
                            ImGui::EndCombo();
                        }
                        if (raster)
                        {
                            if (!grid.slab)
                            {
                                UI::Property("Fog lights");
                                int mode = int(grid.rasterLights);
                                if (ImGui::Combo("##rasterFogLights", &mode, kRasterFogLights, int(std::size(kRasterFogLights))))
                                {
                                    grid.rasterLights = RasterFogLights(mode);
                                    v.rebuild = true;
                                }
                                ImGui::SetItemTooltip("Light sampler keeps all directional lights and samples one local light "
                                                      "per fog sample. Sun Only keeps the Main Light "
                                                      "from Raster lighting. Ambient, APV and emission are unchanged.");
                                if (grid.EffectiveRasterLights() != grid.rasterLights)
                                    ImGui::TextDisabled("Using all lights without fog history");
                                else if (grid.rasterLights == RasterFogLights::SampleOneLocal)
                                {
                                    ImGui::PushID("fog");
                                    SpatialProposal(v, cfg.rasterLightSampler);
                                    ImGui::SetItemTooltip("Shared with Raster lighting. Light BVH favors strong nearby lights "
                                                          "at the fog sample. Uniform gives each local light equal probability. "
                                                          "Fog uses its own history without surface NEE-AT feedback.");
                                    ImGui::PopID();
                                }
                            }
                            v.rebuild |= ImGui::Checkbox("APV fog lighting", &grid.probeLighting);
                        }
                        else
                        {
                            UI::Property("Fog lighting");
                            int method = int(grid.lighting);
                            if (ImGui::Combo("##fogLighting", &method, kFroxelLighting,
                                             int(std::size(kFroxelLighting))))
                            {
                                grid.lighting = uint32_t(method);
                                v.rebuild = true;
                            }
                        }
                        uint32_t sliceCount = std::min(grid.slices, caps.maxImageDimension3D);
                        grid.slice = std::min(grid.slice, sliceCount - 1);
                        if (grid.display && sliceCount > 1)
                            v.rebuild |= UIntProperty("Slice", grid.slice, 0, sliceCount - 1);
                        v.rebuild |= ImGui::Checkbox("Analytic slabs", &grid.slab);
                    }
                    else
                    {
                        RenderScale(v, "Fog render scale", v.pendingFogScale, cfg.fogRenderScalePercent);
                        ImGui::SetItemTooltip(
                            "At 25%%, march one fog ray per 4x4 render pixels. Surface lighting is unchanged.");
                        v.reset |= UIntProperty("View steps", ubo.fogViewSteps, 1, 256);
                    }
                    v.reset |= UIntProperty("Shadow steps", ubo.fogShadowSteps, 1, 64);
                    ImGui::SetItemTooltip("Density samples per volume along each light ray. One is enough for uniform density.");
                }
            }
            if (sections.Show("Viewport", "debug views queues opaque transparency transmission display output sRGB texture LOD mip "
                                          "visibility buffer vbuffer triangle instance id barycentrics facing reactive mask "
                                          "gamma encoding resolution render scale extent matcap brightness reconstruction upscaling FSR"))
            {
                UI::Property("Display");
                DisplayCombo(v);
                ImGui::Checkbox("sRGB for debug views", &v.encodeDebugSrgb);
                ImGui::SetItemTooltip("Apply sRGB encoding to raw debug views. Turn off to display the raw values.");
                if (v.display == Display::Matcap)
                {
                    UI::Property("Matcap");
                    if (ImGui::BeginCombo("##matcap", kMatcaps[v.matcapIndex].label))
                    {
                        for (int i = 0; i < kMatcapCount; ++i)
                            if (ImGui::Selectable(kMatcaps[i].label, v.matcapIndex == i))
                            {
                                v.matcapIndex = i;
                                v.rebuild = true;
                            }
                        ImGui::EndCombo();
                    }
                    FloatProperty("Brightness", v.matcapBrightness, .25f, 8.f, "%.2fx", ImGuiSliderFlags_Logarithmic);
                }
#if FOUNDATION_WITH_FSR
                if (!progressive && v.display == Display::Rendered)
                {
                    UI::Property("Reconstruction");
                    int mode = v.enableFSR ? 1 : 0;
                    if (ImGui::Combo("##reconstruction", &mode, "Bilinear\0FSR 3.1\0"))
                    {
                        v.enableFSR = mode == 1;
                        v.rebuild = true;
                    }
                    ImGui::SetItemTooltip("FSR runs before lens projection. It uses temporal upscaling below 100%% "
                                          "and native AA at 100%% and above. Orthographic views skip FSR.");
                }
#endif
                UI::Property("Base resolution");
                ResolutionCombo(v);
                UI::Property("Render scale");
                ImGui::SliderInt("##scale", &v.pendingScale, kMinRenderScale, kMaxRenderScale, "%d%%",
                                 ImGuiSliderFlags_AlwaysClamp);
                ImGui::SetItemTooltip("Above 100%%, the viewport and Render Image supersample at the selected scale "
                                      "and resolve to the base resolution. 200%% renders four times as many pixels.");
                if (ImGui::IsItemDeactivatedAfterEdit())
                    v.resolutionPercent = v.pendingScale;
                if (!ImGui::IsItemActive())
                    v.pendingScale = v.resolutionPercent;
                UI::Property("Extent");
                if (v.extent != v.displayExtent)
                    ImGui::Text("%u x %u to %u x %u", v.extent.x, v.extent.y, v.displayExtent.x, v.displayExtent.y);
                else
                    ImGui::Text("%u x %u", v.extent.x, v.extent.y);
            }
            if (raster)
            {
                const bool lm = v.LightmapView();
                const bool bakedOnly = lm && (!v.lightmap || v.bakeMode == BakeMode::Unlit || v.lightingOnly);
                if (sections.Show("Culling", "frustum occlusion backfaces backface"))
                {
                    v.rebuild |= Flag("Frustum culling", cfg.cullFlags, CullFlagsBits::Frustum);
                    v.rebuild |= Flag("Occlusion culling", cfg.cullFlags, CullFlagsBits::Occlusion);
                    v.rebuild |= Flag("Backface culling", cfg.cullFlags, CullFlagsBits::Backface);
                    ImGui::SetItemTooltip("Use each material's Face culling mode for rasterized meshes. "
                                          "Turn off to show both sides of all triangles.");
                }
                if (sections.Show("Raster lighting", "force hard shadows shadow preset sun only main light HDRI directional local direct light sampling "
                                                     "reflections indirect lighting quality presets proposal light BVH NEE-AT "
                                                     "probes render scale resolution GI screen traces upsampling bilateral bilinear"))
                {
                    if (bakedOnly)
                        ImGui::TextDisabled("Live lighting is off in this view.");
                    else if (lm)
                        ImGui::TextDisabled("Lightmap replaces screen-space diffuse GI.");
                    ImGui::BeginDisabled(bakedOnly);
                    UI::Property("Lighting Quality");
                    RasterLightingQuality(v);
                    MainLightControl(w);
                    const bool rawShadows = v.display == Display::RTDirect || v.display == Display::RTVisibility;
                    if (!caps.raytracingInline)
                        ImGui::TextDisabled("Hardware ray queries unavailable");
                    else if (v.display == Display::DirectDenoiser)
                        ImGui::TextDisabled("DIRECT reconstruction preview");
                    else if (rawShadows)
                        ImGui::TextDisabled("Raw trace before filtering and composition");
                    else if (v.display != Display::Rendered && !IsNEEATDisplay(v.display))
                        ImGui::TextDisabled("Used by the Rendered output");
                    ImGui::BeginDisabled(!caps.raytracingInline);
                    v.rebuild |= Flag("Ray-traced shadows", cfg.viewFlags, ViewFlagsBits::EnableRasterRTShadows);
                    const bool traceShadows = rawShadows || v.display == Display::DirectDenoiser || (cfg.viewFlags & ViewFlagsBits::EnableRasterRTShadows);
                    ImGui::BeginDisabled(!traceShadows);
                    UI::Property("Shadow preset");
                    int shadowPreset = (cfg.viewFlags & ViewFlagsBits::RasterSunOnlyShadows) ? 1 : 0;
                    if (ImGui::Combo("##shadowPreset", &shadowPreset, "All lights\0Sun Only\0"))
                    {
                        if (shadowPreset) cfg.viewFlags |= ViewFlagsBits::RasterSunOnlyShadows;
                        else cfg.viewFlags &= ~ViewFlagsBits::RasterSunOnlyShadows;
                        v.rebuild = true;
                    }
                    ImGui::SetItemTooltip("Sun Only uses the Main Light's Cast shadows setting. "
                                          "Other lights use unshadowed center samples. Skips Light BVH and NEE-AT.");
                    UI::Property("Direct shadow casters");
                    int casters = int(cfg.rasterShadowCasters);
                    const char* policies[]{"Full", "Cutout only", "Opaque only", "Force opaque (debug)", "Skip traversal (debug)"};
                    if (ImGui::Combo("##shadowCasters", &casters, policies, int(std::size(policies))))
                    {
                        cfg.rasterShadowCasters = RasterShadowCasters(casters);
                        v.rebuild = true;
                    }
                    ImGui::SetItemTooltip("G-buffer direct lighting only. Cutout keeps masked and stochastic shadows.\n"
                                          "Opaque skips those too, including foliage cards. Both ignore blended and transmissive casters.\n"
                                          "Debug options treat all geometry as solid or skip all shadow rays. Both save as Full.");
                    v.rebuild |= Flag("Force hard shadows", cfg.viewFlags, ViewFlagsBits::ForceRasterHardShadows);
                    ImGui::SetItemTooltip("Trace toward light centers or the central direction of a distant light. "
                                          "Scene light sizes are unchanged.");
                    if (!shadowPreset)
                    {
                        UI::Property("Direct light sampling");
                        v.rebuild |= RasterLocalLightSamples(cfg.rasterLocalLightSamples);
                        ImGui::BeginDisabled(!cfg.rasterLocalLightSamples);
                        UI::Property("Light sequence");
                        v.rebuild |= RasterLightSequence(cfg.rasterLightSTBN);
                        LightProposals(v, cfg.rasterLightSampler, cfg.rasterNEEAT);
                        ImGui::EndDisabled();
                    }
                    v.reset |= FloatProperty("Shadow bias", ubo.rasterRTShadowBias, 0.f, .1f, "%.4f");
                    ImGui::EndDisabled();
                    ImGui::EndDisabled();
                    v.rebuild |=
                        Flag("Screen-space reflections", cfg.viewFlags, ViewFlagsBits::EnableRasterRTScreenReflections);
                    ImGui::BeginDisabled(lm);
                    v.rebuild |= Flag("Screen-space indirect lighting", cfg.viewFlags,
                                      ViewFlagsBits::EnableRasterRTScreenIndirect);
                    ImGui::SetItemTooltip("Blend visible surface lighting with baked probes or the sky. "
                                          "Misses keep the local ambient lighting.");
                    ImGui::EndDisabled();
                    ImGui::BeginDisabled(!caps.raytracingInline || !traceShadows);
                    RenderScale(v, "RT Shadow Resolution", v.pendingShadowScale, cfg.rasterShadowScalePercent);
                    ImGui::SetItemTooltip("Per-axis resolution of ray-traced direct lighting and shadow visibility.");
                    ImGui::EndDisabled();
                    const bool screenDiffuse = !lm && (cfg.viewFlags & ViewFlagsBits::EnableRasterRTScreenIndirect);
                    ImGui::BeginDisabled(!screenDiffuse && !(cfg.viewFlags & ViewFlagsBits::EnableRasterRTScreenReflections));
                    RenderScale(v, "RTGI Resolution", v.pendingGIScale, cfg.rasterGIScalePercent);
                    ImGui::SetItemTooltip("Per-axis resolution of screen-space reflections and diffuse GI.");
                    ImGui::EndDisabled();
                    const bool screenGI = cfg.UsesRasterReflections() || cfg.UsesRasterIndirect(lm);
                    const bool separateDirect = cfg.EffectiveRasterDenoiser(screenGI, FOUNDATION_WITH_NRD) == RasterDenoiser::DIRECT;
                    const auto signalScale = std::max(!separateDirect && caps.raytracingInline && traceShadows ? cfg.rasterShadowScalePercent : 0u,
                                                      screenGI ? cfg.rasterGIScalePercent : 0u);
                    ImGui::BeginDisabled(rawShadows || v.display == Display::DirectDenoiser || signalScale == 0 || signalScale >= 100);
                    UI::Property(separateDirect ? "GI upsampling" : "Lighting upsampling");
                    int filter = cfg.rasterBilinearUpsampling ? 1 : 0;
                    if (ImGui::Combo("##lightingUpsampling", &filter, "Bilateral\0Bilinear\0"))
                    {
                        cfg.rasterBilinearUpsampling = filter == 1;
                        v.rebuild = true;
                    }
                    ImGui::SetItemTooltip("Upsample the final lighting grid to render resolution. Bilateral preserves surface "
                                          "edges. Bilinear is faster but can blend lighting across objects.");
                    ImGui::EndDisabled();
                    ImGui::EndDisabled();
                }
                if (sections.Show("Detail and lighting", "LOD threshold minimum point spot incident energy", false))
                {
                    v.reset |= FloatProperty("LOD threshold", ubo.lodThreshold, 1e-8f, 1.f, "%.6f",
                                             ImGuiSliderFlags_Logarithmic);
                    v.rebuild |= FloatProperty("Min. incident energy", cfg.rasterMinLightTileIncidentEnergy, 0.f, 10.f,
                                               "%.4f", ImGuiSliderFlags_Logarithmic);
                }
                if (sections.Show("Screen reflections",
                                  "strength roughness ray distance origin bias depth tolerance border",
                                  false))
                {
                    ImGui::BeginDisabled(bakedOnly || !(cfg.viewFlags & ViewFlagsBits::EnableRasterRTScreenReflections));
                    v.rebuild |= FloatProperty("Strength", cfg.rasterReflectionStrength, 0, 1);
                    v.rebuild |= FloatProperty("Max. roughness", cfg.rasterReflectionMaxRoughness, .01f, 1);
                    v.rebuild |= FloatProperty("Ray distance", cfg.rasterReflectionMaxDistance, .01f, 10000, "%.2f",
                                               ImGuiSliderFlags_Logarithmic);
                    v.rebuild |= FloatProperty("Origin bias", cfg.rasterReflectionOriginBias, 0, .05f, "%.4f");
                    v.rebuild |= FloatProperty("Depth tolerance", cfg.rasterReflectionDepthTolerance, 0, .1f, "%.4f");
                    v.rebuild |= FloatProperty("Border fade", cfg.rasterReflectionScreenFade, 0, .25f);
                    ImGui::EndDisabled();
                }
                if (sections.Show("Screen diffuse GI",
                                  "indirect strength samples ray distance bias tolerance border", false))
                {
                    ImGui::BeginDisabled(lm || !(cfg.viewFlags & ViewFlagsBits::EnableRasterRTScreenIndirect));
                    v.rebuild |= FloatProperty("Strength", cfg.rasterIndirectStrength, 0, 1);
                    ImGui::SetItemTooltip("At zero, use only probes or sky for indirect diffuse lighting. "
                                          "At one, fully trust high-confidence screen hits.");
                    v.rebuild |= UIntProperty("Samples per pixel", cfg.rasterIndirectSamples, 1, 8);
                    v.rebuild |= FloatProperty("Ray distance", cfg.rasterIndirectMaxDistance, .01f, 10000, "%.2f",
                                               ImGuiSliderFlags_Logarithmic);
                    v.rebuild |= FloatProperty("Origin bias", cfg.rasterIndirectOriginBias, 0, .05f, "%.4f");
                    v.rebuild |= FloatProperty("Depth tolerance", cfg.rasterIndirectDepthTolerance, 0, .1f, "%.4f");
                    v.rebuild |= FloatProperty("Border fade", cfg.rasterIndirectScreenFade, 0, .25f);
                    ImGui::EndDisabled();
                }
                if (sections.Show("Ambient occlusion", "GTAO radius intensity bias directions steps", false))
                {
                    v.rebuild |= ImGui::Checkbox("Enable GTAO", &v.enableGTAO);
                    ImGui::SetItemTooltip("For steadier ambient occlusion, enable Temporal accumulation under Denoising "
                                          "with RELAX or DIRECT.");
                    ImGui::BeginDisabled(!v.enableGTAO);
                    v.reset |= FloatProperty("Radius (pixels)", v.gtao.radiusPixels, 4, 96);
                    v.reset |= FloatProperty("Radius (world)", v.gtao.radiusWorld, .1f, 8);
                    v.reset |= FloatProperty("Intensity", v.gtao.intensity, 0, 6);
                    v.reset |= FloatProperty("Bias", v.gtao.bias, 0, .25f);
                    v.reset |= UIntProperty("Directions", v.gtao.directionCount, 1, 8);
                    v.reset |= UIntProperty("Steps", v.gtao.stepCount, 1, 16);
                    ImGui::EndDisabled();
                }
                if (sections.Show("Temporal anti-aliasing", "TAA history jitter samples neighborhood clamp", false))
                {
                    ImGui::BeginDisabled(v.builtFSR);
                    v.rebuild |= ImGui::Checkbox("Enable TAA", &v.enableTAA);
                    ImGui::EndDisabled();
                    ImGui::BeginDisabled(!v.enableTAA || v.builtFSR);
                    v.reset |= FloatProperty("History weight", v.taa.historyWeight, 0, .99f);
                    v.reset |= FloatProperty("Jitter spread", v.taa.jitterSpread, 0, 2);
                    v.reset |= UIntProperty("Samples", v.taa.sampleCount, 2, 32);
                    v.reset |= ImGui::Checkbox("Neighborhood clamp", &v.taa.neighborhoodClamp);
                    ImGui::EndDisabled();
                }
            }
            else
            {
                if (sections.Show("Sampling",
                                  progressive
                                      ? "sequence sampler Sobol PCG proposal light BVH NEE-AT samples per frame render samples time limit viewport sample limit"
                                      : "sequence sampler Sobol PCG proposal light BVH NEE-AT"))
                {
                    UI::Property("Sequence");
                    int sampler = int(cfg.ptSampler);
                    if (ImGui::Combo("##sampler", &sampler, "PCG\0Sobol\0"))
                    {
                        cfg.ptSampler = PTSampler(sampler);
                        v.rebuild = true;
                    }
                    LightProposals(v, cfg.lightSamplerMode, cfg.ptNEEAT);
                    w.EditValue(ImGui::Checkbox("Emissive triangles in scene BVH", &w.scene->emissiveNEE),
                                "Edit Emissive Sampling", Section::Settings);
                    ImGui::SetItemTooltip("Shared by all cameras using this scene.");
                    if (progressive)
                    {
                        UI::Property("Render Samples");
                        if (ImGui::InputInt("##renderSamples", &v.renderSamples))
                            v.renderSamples = std::max(0, v.renderSamples);
                        ImGui::SetItemTooltip("Samples per pixel for a still render. Zero removes the sample limit.");
                        UI::Property("Render time limit (s)");
                        if (ImGui::InputInt("##renderSeconds", &v.renderSeconds))
                            v.renderSeconds = std::max(0, v.renderSeconds);
                        ImGui::SetItemTooltip("Finish the still render after this many seconds. Zero removes the time limit.");
                        UI::Property("Samples per frame");
                        v.reset |= UIntSlider("##spp", ubo.ptSamplesPerPixel, 1, 64);
                        UI::Property("Viewport sample limit");
                        ImGui::SliderInt("##limit", &v.sampleLimit, 0, 4096, v.sampleLimit ? "%d" : "Off",
                                         ImGuiSliderFlags_Logarithmic);
                        ImGui::Checkbox("Pause tracing", &v.paused);
                        UI::Property("Accumulated");
                        ImGui::Text("%u spp", ubo.accumulatedFrames);
                        if (ImGui::Button("Restart accumulation"))
                            v.reset = true;
                    }
                }
                if (sections.Show("Light paths", "maximum bounces firefly clamp primary lights visible"))
                {
                    int preset = CurrentPathPreset(ubo);
                    if (UI::ModeButtons("Path preset", preset, {pathPresets[0].name, pathPresets[1].name,
                                                                pathPresets[2].name, pathPresets[3].name}))
                    {
                        ubo.ptMaxBounces = pathPresets[preset].bounces;
                        ubo.ptFireflyClamp = pathPresets[preset].fireflyClamp;
                        v.reset = true;
                    }
                    UI::Property("Max. bounces");
                    v.reset |= UIntSlider("##bounces", ubo.ptMaxBounces, 0, 100);
                    UI::Property("Firefly clamp");
                    v.reset |= ImGui::SliderFloat("##clamp", &ubo.ptFireflyClamp, 1, 100, "10^%.1f",
                                                  ImGuiSliderFlags_AlwaysClamp);
                    v.rebuild |= ImGui::Checkbox("Energy compensation", &cfg.energyCompensation);
                    if (ImGui::Checkbox("Show analytic lights to camera", &cfg.ptPrimaryLightVisibility))
                    {
                        ubo.ptPrimaryLightVisibility = cfg.ptPrimaryLightVisibility;
                        v.reset = true;
                    }
                }
                if (!progressive && sections.Show("Radiance cache", "SHARC lighting cache", false))
                {
                    v.rebuild |= ImGui::Checkbox("Enable SHARC", &cfg.ptSharc);
                    if (!v.Supports(v.display))
                        v.SetDisplay(Display::Rendered);
                }
                if (sections.Show("Performance", "shader execution reordering SER", false))
                {
                    ImGui::BeginDisabled(!caps.shaderExecutionReordering);
                    v.rebuild |= ImGui::Checkbox("Shader execution reordering", &cfg.ptShaderExecutionReordering);
                    ImGui::EndDisabled();
                }
            }
            if (!progressive &&
                sections.Show("Denoising",
                              "NVIDIA NRD RELAX denoiser temporal diffuse specular history checkerboard lighting "
                              "sampling resolution auto DIRECT reconstruction confidence spatial atrous iterations"))
            {
                if (raster)
                {
                    const bool preview = v.display == Display::DirectDenoiser;
                    const bool screenGI = cfg.UsesRasterReflections() || cfg.UsesRasterIndirect(v.LightmapView());
                    UI::Property("Rendered lighting");
                    v.rebuild |= RasterDenoiserCombo(cfg, screenGI);
                    const auto mode = cfg.EffectiveRasterDenoiser(screenGI, FOUNDATION_WITH_NRD);
                    if (preview) ImGui::TextDisabled("Preview always uses DIRECT.");
                    if (mode == RasterDenoiser::DIRECT && screenGI && FOUNDATION_WITH_NRD)
                        ImGui::TextDisabled("RELAX filters only active SSR and SSGI signals.");
                    ImGui::BeginDisabled(!preview && mode == RasterDenoiser::Raw);
                    v.rebuild |= ImGui::Checkbox("Temporal accumulation", &cfg.rasterDenoiseTemporal);
                    ImGui::SetItemTooltip("Accumulate lighting over time. Also stabilizes GTAO before lighting when enabled.");
                    if (FOUNDATION_WITH_NRD && !preview && mode != RasterDenoiser::Raw &&
                        (screenGI || (mode == RasterDenoiser::RELAX && (cfg.viewFlags & ViewFlagsBits::EnableRasterRTShadows))))
                    {
                        v.rebuild |= UIntProperty("RELAX iterations", cfg.rasterRelaxIterations, 2, 8);
                        ImGui::SetItemTooltip("Number of A-trous spatial filtering passes. Fewer passes save GPU time but can leave more noise.");
                    }
                    if (preview || mode == RasterDenoiser::DIRECT)
                    {
                        v.rebuild |= ImGui::Checkbox("DIRECT spatial filter", &cfg.rasterDirectSpatial);
                        UI::Property("Shading confidence");
                        int source = int(cfg.rasterDirectConfidence);
                        if (ImGui::Combo("##directConfidence", &source, "Hybrid\0Sampling prior\0Observed moments\0"))
                        {
                            cfg.rasterDirectConfidence = uint32_t(source);
                            v.rebuild = true;
                        }
                        ImGui::SetItemTooltip("Hybrid shifts from the sampling prior to per-lobe confidence over eight frames. Confidence estimates noise per visibility sample.");
                    }
                    ImGui::EndDisabled();
                }
                else
                {
#if FOUNDATION_WITH_NRD
                    v.rebuild |= ImGui::Checkbox("Enable RELAX", &cfg.ptDenoise);
                    ImGui::BeginDisabled(!cfg.ptDenoise);
                    v.rebuild |= ImGui::Checkbox("Temporal accumulation", &cfg.ptDenoiseTemporal);
                    UI::Property("Lighting samples");
                    int sampling = int(cfg.ptLightingSampling);
                    if (ImGui::Combo("##lightingSamples", &sampling, kPTLightingSamplingNames,
                                     IM_ARRAYSIZE(kPTLightingSamplingNames)))
                    {
                        cfg.ptLightingSampling = PTLightingSampling(sampling);
                        v.rebuild = true;
                    }
                    ImGui::SetItemTooltip("Checkerboard alternates diffuse and specular samples each frame. "
                                          "Half height and quarter resolution also reduce the RELAX workload.");
                    ImGui::BeginDisabled(!cfg.ptDenoiseTemporal);
                    v.rebuild |= UIntProperty("Diffuse history", cfg.ptDenoiseDiffuseHistory, 1, 64);
                    v.rebuild |= UIntProperty("Specular history", cfg.ptDenoiseSpecularHistory, 1, 64);
                    ImGui::EndDisabled();
                    ImGui::EndDisabled();
#else
                    ImGui::TextWrapped("RELAX requires a build with FOUNDATION_WITH_NRD enabled.");
#endif
                }
            }
            if (caps.raytracingInline && sections.Show("Ray tracing geometry", "BLAS LOD error mesh detail", false))
            {
                bool const baking = w.BakeModeLocked();
                ImGui::BeginDisabled(baking || w.still || w.game);
                if (FloatProperty("BLAS LOD error", v.blasLODError, 0.f, 100.f, "%.6f", ImGuiSliderFlags_Logarithmic))
                    for (auto& [id, other] : w.views)
                        other.blasLODError = v.blasLODError;
                ImGui::SetItemTooltip("Object-space simplification error for static ray geometry in all views. "
                                      "Zero keeps the original triangles. Bakes always use zero.");
                ImGui::EndDisabled();
                float active;
                auto status = w.scene->gpu->QueryStaticMeshLOD(active);
                ImGui::TextDisabled("Active error %.6g%s", active, status == GPUScene::Result::InProgress ?
                                    "   Building..." : baking ? "   Baking at LOD 0" : "");
            }
            if (sections.Show("Textures", "PT mip streaming path tracing resident budget preset upload feedback detail bias fixed residency bake mip level "
                                          "mip filtering anisotropy trilinear force mip zero LOD", false))
            {
                auto& gpu = *w.scene->gpu;
                auto& streaming = gpu.textureStreaming;
                auto stats = gpu.GetTextureStreamingStats();
                static constexpr uint32_t budgets[] = {128, 256, 512};
                int preset = -1;
                for (int i = 0; i < IM_ARRAYSIZE(budgets); ++i)
                    if (streaming.budgetMiB == budgets[i])
                        preset = i;
                if (UI::ModeButtons("Resident budget preset", preset, {"Low 128 MiB", "Mid 256 MiB", "High 512 MiB"}))
                    streaming.budgetMiB = budgets[preset];
                UIntProperty("Resident budget (MiB)", streaming.budgetMiB, 1, 8192);
                UIntProperty("Upload per frame (MiB)", streaming.uploadMiB, 1, 64);
                ImGui::BeginDisabled(w.lightmapJob || w.probeBake.Active() || (w.still && w.still->ubo.accumulatedFrames));
                ImGui::BeginDisabled(streaming.fixed);
                ImGui::Checkbox("PT mip streaming", &streaming.streamPT);
                ImGui::SetItemTooltip("Stream textures for Progressive PT and Realtime PT, including still renders. "
                                      "Early samples keep their original texture detail. Disable to wait for Bake Mip Level.");
                ImGui::Checkbox("Sampler feedback", &streaming.feedback);
                ImGui::SetItemTooltip("Collect material mip requests from raster and path-traced views.");
                ImGui::SliderInt("Texture detail bias", &streaming.detailBias, -4, 4, "%d mips");
                ImGui::EndDisabled();
                ImGui::Checkbox("Fixed residency", &streaming.fixed);
                ImGui::SetItemTooltip("Pin Bake Mip Level for all views. Overrides PT mip streaming.");
                UIntProperty("Bake Mip Level", streaming.fixedMip, 0, 15);
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("Fixed PT uses this mip on every path, including reflections. "
                                      "It also sets the finest resident mip for raster stills and probe bakes. "
                                      "0 is full resolution. Each higher level halves the width and height.");
                ImGui::EndDisabled();
                constexpr double mib = 1048576.0;
                ImGui::Text("%u streamed textures, %.1f / %u MiB resident", stats.textures,
                            stats.resident / mib, streaming.budgetMiB);
                ImGui::Text("Pending %.1f, retiring %.1f, uploaded %.1f MiB", stats.pending / mib,
                            stats.retiring / mib, stats.uploaded / mib);
                if (stats.waitingForFixedMip)
                    ImGui::Text("Loading textures for Bake Mip Level %u.", streaming.fixedMip);
                ImGui::Separator();
                v.rebuild |= ImGui::Checkbox("Anisotropic filtering", &cfg.textureAnisoEnable);
                ImGui::BeginDisabled(!cfg.textureAnisoEnable);
                v.rebuild |= FloatProperty("Anisotropy", cfg.textureAnisoLevel, 1, 16, "%.0f");
                ImGui::EndDisabled();
                v.rebuild |= ImGui::Checkbox("Trilinear filtering", &cfg.textureTrilinear);
                ImGui::BeginDisabled(v.TracesPaths() && streaming.PathTracingMip() >= 0);
                v.rebuild |= ImGui::Checkbox("Force mip level 0", &cfg.forceTextureLOD0);
                ImGui::EndDisabled();
            }
            if (sections.Show("Material overrides", "white base color diffuse only", false))
            {
                v.rebuild |= Flag("White base color", cfg.materialFlags, MaterialFlagsBits::DbgWhiteBaseColor);
                v.rebuild |= Flag("Diffuse only", cfg.materialFlags, MaterialFlagsBits::DbgDiffuseOnly);
            }
            PostprocessProperties(w, v, sections);
        }

        constexpr const char* projectionSearch =
            "projection view lens near clip orbit camera perspective orthographic height panini fisheye equisolid "
            "panoramic vertical field of view FOV";

        int ProjectionCombo(int current, CameraView const* orbit = nullptr)
        {
            constexpr const char* names[] = {"Perspective", "Panoramic", "Panini", "Fisheye", "Orthographic",
                                             "Fisheye (Equisolid)"};
            UI::Property("Projection");
            int next = current;
            if (ImGui::BeginCombo("##projection", names[current]))
            {
                for (int i = 0; i < IM_ARRAYSIZE(names); ++i)
                {
                    // Scene cameras are shared by views that may use different renderers.
                    if (orbit && orbit->EffectiveProjection(i) != i)
                        continue;
                    if (ImGui::Selectable(names[i], current == i))
                        next = i;
                    if (current == i)
                        ImGui::SetItemDefaultFocus();
                    if (!orbit && i == int(CameraProjection::Panoramic))
                        ImGui::SetItemTooltip("Panoramic requires Progressive PT. Other renderers preview it in perspective.");
                }
                ImGui::EndCombo();
            }
            return next;
        }

        bool SceneProjectionProperties(SceneCamera& camera, float aspect = 0.f)
        {
            bool changed = SetSceneCameraProjection(camera, ProjectionCombo(camera.projection));
            const bool ortho = camera.projection == int(CameraProjection::Orthographic);
            UI::Property(ortho ? "View height" : "Vertical FOV");
            if (ortho)
            {
                float oldHeight = 2.f * (aspect > 0 ? camera.OrthoHalfHeight(aspect) : camera.orthoHalfSize.y);
                float height = oldHeight;
                if (ImGui::DragFloat("##height", &height, .02f, .001f, 1e7f, "%.3f m", ImGuiSliderFlags_AlwaysClamp))
                {
                    camera.orthoHalfSize *= height / oldHeight;
                    changed = true;
                }
            }
            else
                changed |= ImGui::SliderAngle("##fov", &camera.fov, 1.f, 179.f, "%.1f deg", ImGuiSliderFlags_AlwaysClamp);
            UI::Property("Near clip");
            float maxNear = ortho ? camera.farClip * .999f : FLT_MAX;
            changed |= ImGui::DragFloat("##near", &camera.nearClip, .001f, .001f, maxNear, "%.3f m",
                                        ImGuiSliderFlags_AlwaysClamp);
            return changed;
        }

        void CameraProperties(Workspace& w, CameraView& v, Sections& sections)
        {
            auto& scene = *w.scene;
            bool showProjection = sections.Show("Projection", projectionSearch);
            if (showProjection)
            {
                UI::Property("View");
                SceneCameraCombo(v, scene);
            }
            auto* bound = v.sceneCamera < 0 ? nullptr : &scene.cameras[v.sceneCamera];
            if (showProjection)
            {
                if (bound)
                {
                    float aspect = v.extent.y ? float(v.extent.x) / v.extent.y : 1.f;
                    if (SceneProjectionProperties(*bound, aspect))
                        w.CameraEdited(v.sceneCamera, nullptr, false);
                    if (v.EffectiveProjection(bound->projection) != bound->projection)
                        ImGui::TextWrapped("This view previews the panoramic camera in perspective. "
                                           "Switch to Progressive PT for the panorama.");
                }
                else
                {
                    const int current = v.EffectiveProjection(v.projection);
                    const int next = ProjectionCombo(current, &v);
                    if (next != current)
                        v.SetProjection(next);
                    const bool ortho = next == int(CameraProjection::Orthographic);
                    UI::Property(ortho ? "View height" : "Vertical FOV");
                    if (ortho)
                    {
                        float height = 2.f * v.orthoHalfHeight;
                        if (ImGui::DragFloat("##height", &height, .02f, .001f, 1e7f, "%.3f m", ImGuiSliderFlags_AlwaysClamp))
                        {
                            v.orthoHalfHeight = height * .5f;
                            v.reset = true;
                        }
                    }
                    else
                        v.reset |= ImGui::DragFloat("##fov", &v.fov, .2f, 1, 179, "%.1f deg", ImGuiSliderFlags_AlwaysClamp);
                    UI::Property("Near clip");
                    v.reset |= ImGui::DragFloat("##near", &v.nearClip, .001f, .001f, 10, "%.3f m",
                                                ImGuiSliderFlags_AlwaysClamp);
                }
                if (FisheyeCropped(v.ubo))
                    ImGui::TextWrapped("%s", fisheyeCropHint);
            }
            if (sections.Show("Physical lens", lensSearch) &&
                PhysicalLensProperties(w, bound ? bound->lens : v.lens, v, v.sceneCamera))
                w.CameraEdited(v.sceneCamera, &v, true);
            if (v.sceneCamera < 0 &&
                sections.Show("Navigation", "orbit fly WASD move speed shift accelerate brake controls", false))
            {
                FloatProperty("Move speed", v.moveSpeed, .1f, 50, "%.1f", ImGuiSliderFlags_Logarithmic);
                ImGui::TextWrapped("Hold the right mouse button to look around and use WASD to fly. Hold Shift to "
                                   "accelerate. Release Shift to slow down or release WASD to coast to a stop. "
                                   "Release the right mouse button to stop immediately.");
                ImGui::TextWrapped("Left-drag to orbit the selection. Hold Alt to orbit over a transform handle. "
                                   "Middle-drag to pan. Scroll to zoom.");
            }
            if (sections.Show("Workspace overlays", "floor grid transform gizmos skeleton light camera volume BVH bounds "
                                                     "scene statistics meshes vertices triangles curves materials Lua frametime FPS async compute"))
            {
                ImGui::Checkbox("Transform gizmos", &w.gizmos);
                ImGui::Checkbox("Floor grid", &w.showGrid);
                ImGui::Checkbox("Scene statistics", &w.showSceneStatistics);
                ImGui::Checkbox("Light gizmos", &w.showLights);
                ImGui::Checkbox("Camera gizmos", &w.showCameras);
                ImGui::Checkbox("Volume bounds", &w.showVolumes);
                ImGui::Checkbox("Light BVH bounds", &w.showLightBVH);
                ImGui::Checkbox("Skeleton overlay", &w.bones);
                ImGui::Checkbox("Lua gizmos", &w.showScriptGizmos);
            }
        }

        template <typename Color>
        bool ColorProperty(const char* label, Color& linear)
        {
            UI::Property(label);
            ImGui::PushID(label);
            auto display = glm::convertLinearToSRGB(linear);
            bool changed = Color::length() == 4 ? ImGui::ColorEdit4("##color", &display.x, ImGuiColorEditFlags_Float)
                                                : ImGui::ColorEdit3("##color", &display.x, ImGuiColorEditFlags_Float);
            if (changed)
                linear = glm::convertSRGBToLinear(display);
            ImGui::PopID();
            return changed;
        }

        bool HDRColorProperty(const char* label, float3& linear)
        {
            const float3 original = linear;
            UI::Property(label);
            ImGui::PushID(label);
            const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
            const float width = ImGui::CalcItemWidth();
            const ImVec2 caption = ImGui::CalcTextSize("HDR");
            const float fullWidth = caption.x + 2 * ImGui::GetStyle().FramePadding.x;
            const bool compact = width < fullWidth + 3 * (ImGui::CalcTextSize("0.000").x + 2 * spacing);
            const float swatch = compact ? ImGui::GetFrameHeight() : fullWidth;
            ImGui::SetNextItemWidth(std::max(1.f, width - swatch - spacing));
            ImGui::DragFloat3("##linear", &linear.x, .01f, 0.f, FLT_MAX, "%.3f", ImGuiSliderFlags_AlwaysClamp);
            ImGui::SetItemTooltip("Linear RGB  %.6g, %.6g, %.6g", linear.x, linear.y, linear.z);

            // Scale all channels together so the swatch keeps its hue above display white.
            const float peak = std::max({1.f, linear.x, linear.y, linear.z});
            const float3 preview = glm::convertLinearToSRGB(linear / peak);
            ImGui::SameLine(0, spacing);
            if (ImGui::ColorButton("##swatch", {preview.x, preview.y, preview.z, 1.f},
                                   ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop, {swatch, 0}))
                ImGui::OpenPopup("##picker");
            if (!compact && ImGui::IsItemVisible())
            {
                const bool light = glm::dot(linear / peak, float3(.2126f, .7152f, .0722f)) > .18f;
                const ImVec2 pos = ImGui::GetItemRectMin() + (ImGui::GetItemRectSize() - caption) * .5f;
                const ImU32 ink = ImGui::GetColorU32(light ? IM_COL32_BLACK : IM_COL32_WHITE);
                ImGui::GetWindowDrawList()->AddText(pos, ink, "HDR");
            }
            ImGui::SetItemTooltip("Pick an HDR color and adjust exposure");

            if (ImGui::BeginPopup("##picker"))
            {
                // Keep exposure fixed while editing the picker's value axis, even when the peak changes.
                auto* storage = ImGui::GetStateStorage();
                const ImGuiID scaleId = ImGui::GetID("##scale");
                if (ImGui::IsWindowAppearing())
                    storage->SetFloat(scaleId, peak);
                const float scale = storage->GetFloat(scaleId, 1.f);
                const float3 tint = linear / scale;
                float3 display = glm::convertLinearToSRGB(tint);
                ImGui::PushItemWidth(UI::Pixels(224));
                ImGui::TextDisabled("Tint (sRGB)");
                constexpr auto flags = ImGuiColorEditFlags_NoSidePreview | ImGuiColorEditFlags_NoSmallPreview |
                                       ImGuiColorEditFlags_InputRGB | ImGuiColorEditFlags_DisplayHex;
                if (ImGui::ColorPicker3("##tint", &display.x, flags))
                    linear = glm::convertSRGBToLinear(glm::clamp(display, 0.f, 1.f)) * scale;
                float ev = std::log2(scale);
                if (ImGui::DragFloat("##exposure", &ev, .02f, -126.f, 127.f, "Exposure  %+.2f EV",
                                     ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoRoundToFormat))
                {
                    const float newScale = std::exp2(ev);
                    storage->SetFloat(scaleId, newScale);
                    linear = tint * newScale;
                }
                ImGui::SetItemTooltip("+1 EV doubles emission. Ctrl-click to enter a value.");
                ImGui::PopItemWidth();
                ImGui::EndPopup();
            }
            ImGui::PopID();
            return linear != original;
        }

        void EnvironmentProperties(Workspace& w, Sections& sections)
        {
            if (!sections.Show("Environment light",
                               "source solid color tint strength power HDRI map azimuth rotation cast shadows main light directional sun extraction threshold angle prefiltered sky preview mip"))
                return;
            auto& scene = *w.scene;
            bool mapped = scene.environmentMap && scene.useEnvironmentMap;
            UI::Property("Source");
            if (ImGui::BeginCombo("##source", mapped ? "HDRI" : "Solid color"))
            {
                if (ImGui::Selectable("Solid color", !mapped) && mapped)
                {
                    scene.useEnvironmentMap = false;
                    w.Edited("Edit Environment", Fields(Section::Settings));
                }
                ImGui::BeginDisabled(w.game && !scene.environmentMap);
                if (ImGui::Selectable("HDRI", mapped) && !mapped)
                {
                    if (scene.environmentMap)
                    {
                        scene.useEnvironmentMap = true;
                        w.Edited("Edit Environment", Fields(Section::Settings));
                    }
                    else
                        RequestOpen(w.window, environmentPathEvent);
                }
                ImGui::EndDisabled();
                ImGui::EndCombo();
            }
            mapped = scene.environmentMap && scene.useEnvironmentMap;
            w.EditValue(ColorProperty(mapped ? "Tint" : "Color", mapped ? scene.environmentTint : scene.environment),
                        "Edit Environment", Section::Settings);
            UI::Property("Strength");
            w.EditValue(ImGui::DragFloat("##strength", &scene.environmentPower, .05f, 0.f, FLT_MAX, "%.3f",
                                         ImGuiSliderFlags_AlwaysClamp),
                        "Edit Environment", Section::Settings);
            w.EditValue(ImGui::Checkbox("Cast shadows", &scene.environmentUseShadow), "Edit Environment",
                        Section::Settings);
            ImGui::SetItemTooltip("Cast shadows for the extracted sun and for direct environment samples in path tracing.");
            MainLightControl(w);
            if (mapped)
            {
                w.EditValue(FloatProperty("Azimuth", scene.environmentAzimuth, -360.f, 360.f, "%.1f deg"),
                            "Edit Environment", Section::Settings);
                ImGui::BeginDisabled(bool(w.game) || w.BakeModeLocked());
                UI::Property("Sun extraction");
                int mode = int(scene.environmentSunMode);
                if (ImGui::Combo("##sunExtraction", &mode, "Off\0Auto\0Manual\0"))
                {
                    scene.environmentSunMode = EnvironmentSunMode(mode);
                    w.environmentFailed = false;
                    w.Edited("Edit Sun Extraction", Fields(Section::Settings));
                }
                ImGui::SetItemTooltip("Split one bright disk into a directional light for raster lighting and baking. "
                                      "Path tracing and the visible background keep the full HDRI.");
                if (scene.environmentSunMode == EnvironmentSunMode::Manual)
                {
                    UI::Property("Sun threshold");
                    w.EditValue(ImGui::DragFloat("##sunThreshold", &scene.environmentSunThreshold, .1f, .0001f,
                                                 FLT_MAX, "%.4g", ImGuiSliderFlags_AlwaysClamp),
                                "Edit Sun Threshold", Section::Settings);
                    ImGui::SetItemTooltip("Peak RGB in the source HDRI. Only excess energy goes to the sun.");
                    w.EditValue(FloatProperty("Sun angle", scene.environmentSunAngle, 0.f, 180.f, "%.2f deg"),
                                "Edit Sun Angle", Section::Settings);
                    ImGui::SetItemTooltip("Angular diameter in degrees. Zero uses the measured solid angle.");
                }
                ImGui::EndDisabled();
                if (scene.environmentSunMode != EnvironmentSunMode::Off)
                {
                    auto settings = scene.SunSettings();
                    auto const& sun = scene.environmentSun;
                    if (settings.mode == EnvironmentSunMode::Off)
                        ImGui::TextDisabled("Using the authored directional light.");
                    else
                    {
                        w.environmentPreview = true;
                        if (!w.environmentHandles.specular.IsValid() || settings != scene.publishedSunSettings)
                            ImGui::TextDisabled("Waiting for sky lighting.");
                        else if (sun.diameter > 0)
                            ImGui::TextDisabled("Detected %.2f deg   %.1f%% of sky energy",
                                                degrees(sun.diameter), 100.f * sun.fraction);
                        else
                            ImGui::TextDisabled("No single bright disk above the horizon.");
                    }
                }
                if (w.environmentFailed && ImGui::Button("Retry environment lighting"))
                    w.environmentFailed = false;
                if (scene.environmentRadianceScale > 1)
                    ImGui::TextDisabled("RGB9E5 scale  x%.0f", scene.environmentRadianceScale);
                UI::Property("Map");
                ImGui::BeginDisabled(bool(w.game));
                if (ImGui::Button("Replace HDRI..."))
                    RequestOpen(w.window, environmentPathEvent);
                ImGui::EndDisabled();
                ImGui::SetItemTooltip("%u x %u", scene.environmentMap->GetWidth(), scene.environmentMap->GetHeight());
                w.probePreview.DrawCapture(w);
            }
        }

        void MaterialShaderControls(Workspace& w, GSMaterial& m)
        {
            // Unlit uses the Principled block for path tracing. Commit both fields as one shader choice.
            struct Shader
            {
                const char* name;
                uint32_t shaderBlockID, unlit;
            };
            static constexpr Shader shaders[] = {{"Principled", 0, 0}, {"Hair", 1, 0}, {"Unlit", 0, 1}};
            static constexpr const char* alphaModes[] = {"Stochastic", "Blended", "Additive", "Discard"};
            auto current = std::ranges::find_if(shaders, [&](const Shader& shader)
            { return m.shaderBlockID == shader.shaderBlockID && m.unlit == shader.unlit; });
            int alphaMode = int(m.alphaMode);
            UI::Property("Shader");
            if (ImGui::BeginCombo("##shader", current == std::end(shaders) ? "Custom" : current->name,
                                  ImGuiComboFlags_HeightLarge))
            {
                for (auto const& shader : shaders)
                {
                    bool selected = current == &shader;
                    if (ImGui::Selectable(shader.name, selected) && !selected)
                    {
                        m.shaderBlockID = shader.shaderBlockID;
                        m.unlit = shader.unlit;
                        w.Edited("Set Material Shader", Fields(Section::Materials));
                    }
                    if (selected)
                        ImGui::SetItemDefaultFocus();
                    if (shader.unlit)
                        ImGui::SetItemTooltip("Raster uses base color plus emission. Fog still applies. "
                                              "Path tracing uses Principled.");
                }
                ImGui::SeparatorText("Alpha Mode");
                for (int i = 0; i < IM_ARRAYSIZE(alphaModes); ++i)
                    if (ImGui::Selectable(alphaModes[i], alphaMode == i))
                        alphaMode = i;
                ImGui::EndCombo();
            }

            int cull = int(m.cullMode);
            UI::Property("Face culling");
            if (ImGui::Combo("##cull", &cull, "Back\0None (double-sided)\0Front\0"))
            {
                m.cullMode = GSCullMode(cull);
                w.Edited("Edit Material", Fields(Section::Materials));
            }
            ImGui::SetItemTooltip("Applies to path-traced meshes and to rasterized meshes when Backface culling is enabled.");
            UI::Property("Alpha Mode");
            ImGui::Combo("##alphaMode", &alphaMode, alphaModes, IM_ARRAYSIZE(alphaModes));
            if (alphaMode != int(m.alphaMode))
            {
                m.alphaMode = GSAlphaMode(alphaMode);
                w.Edited("Set Alpha Mode", Fields(Section::Materials));
            }
            ImGui::SetItemTooltip("Stochastic samples coverage. Blended attenuates the background. Additive uses alpha "
                                  "as intensity. Discard cuts holes below the threshold. Transmission takes priority.");
            if (m.alphaMode == GSAlphaMode::Discard)
                w.EditValue(FloatProperty("Alpha cutoff", m.alphaCutoff, 0, 1), "Edit Material", Section::Materials);
        }

        void MaterialControls(Workspace& w, Span<const int> slots, bool sceneMaterials)
        {
            int& material = w.activeMaterial;
            UI::Property("Material");
            if (ImGui::BeginCombo("##slot", w.scene->materialNames[material].c_str()))
            {
                int count = int(sceneMaterials ? w.scene->materials.size() : slots.size());
                for (int i = 0; i < count; ++i)
                {
                    int id = sceneMaterials ? i : slots[i];
                    ImGui::PushID(id);
                    if (ImGui::Selectable(w.scene->materialNames[id].c_str(), id == material))
                        material = id;
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            ImGui::PushID(material);
            auto& m = w.scene->materials[material];
            MaterialShaderControls(w, m);
            ImGui::Separator();
            w.EditValue(ColorProperty("Base color", m.baseColorFactor), "Edit Material", Section::Materials);
            w.EditValue(HDRColorProperty("Emission", m.emissiveFactor), "Edit Material", Section::Materials);
            w.EditValue(FloatProperty("Normal scale", m.normalScale, -8, 8), "Edit Material", Section::Materials);
            w.EditValue(FloatProperty("IOR", m.ior, 1, 3), "Edit Material", Section::Materials);
            if (m.shaderBlockID != 1)
            {
                w.EditValue(FloatProperty("Metallic", m.metallicFactor, 0, 1), "Edit Material", Section::Materials);
                w.EditValue(FloatProperty("Roughness", m.roughnessFactor, 0, 1), "Edit Material", Section::Materials);
                w.EditValue(FloatProperty("Transmission", m.transmissionFactor, 0, 1), "Edit Material",
                            Section::Materials);
                w.EditValue(FloatProperty("Specular", m.specularFactor, 0, 1), "Edit Material", Section::Materials);
                w.EditValue(ColorProperty("Specular tint", m.specularColorFactor), "Edit Material", Section::Materials);
                w.EditValue(FloatProperty("Anisotropy", m.anisotropyStrength, 0, 1), "Edit Material",
                            Section::Materials);
                UI::Property("Anisotropy rotation");
                w.EditValue(ImGui::DragFloat("##rotation", &m.anisotropyRotation, .01f, 0, 0, "%.3f rad"),
                            "Edit Material", Section::Materials);
                w.EditValue(ColorProperty("Sheen", m.sheenColorFactor), "Edit Material", Section::Materials);
                w.EditValue(FloatProperty("Sheen roughness", m.sheenRoughnessFactor, 0, 1), "Edit Material",
                            Section::Materials);
                w.EditValue(FloatProperty("Clearcoat", m.clearcoatFactor, 0, 1), "Edit Material", Section::Materials);
                w.EditValue(FloatProperty("Coat roughness", m.clearcoatRoughnessFactor, 0, 1), "Edit Material",
                            Section::Materials);
                w.EditValue(FloatProperty("Subsurface", m.subsurfaceFactor, 0, 1), "Edit Material", Section::Materials);
                w.EditValue(ColorProperty("Subsurface tint", m.subsurfaceColor), "Edit Material", Section::Materials);
                UI::Property("Radius");
                w.EditValue(ImGui::DragFloat3("##radius", &m.subsurfaceRadius.x, .001f, 0, FLT_MAX), "Edit Material",
                            Section::Materials);
                w.EditValue(FloatProperty("Subsurface scale", m.subsurfaceScale, 0, 1), "Edit Material",
                            Section::Materials);
            }
            else
            {
                w.EditValue(FloatProperty("Longitudinal roughness", m.hairBetaM, 0, 1), "Edit Material",
                            Section::Materials);
                w.EditValue(FloatProperty("Azimuthal roughness", m.hairBetaN, 0, 1), "Edit Material",
                            Section::Materials);
                w.EditValue(FloatProperty("Cuticle tilt", m.hairAlpha, -90, 90, "%.3f deg"), "Edit Material",
                            Section::Materials);
            }
            if (!w.scene->textures.empty() && ImGui::TreeNode("Texture slots"))
            {
                auto texture = [&](const char* label, uint32_t& index, GSUVTransform& uv)
                {
                    UI::Property(label);
                    ImGui::PushID(label);
                    String preview = index == UINT32_MAX ? String("None") : Format("Texture {}", index);
                    if (ImGui::BeginCombo("##texture", preview.c_str()))
                    {
                        if (ImGui::Selectable("None", index == UINT32_MAX))
                        {
                            index = UINT32_MAX;
                            w.Edited("Edit Material", Fields(Section::Materials));
                        }
                        for (uint32_t i = 0; i < w.scene->textures.size(); ++i)
                            if (ImGui::Selectable(Format("Texture {}", i).c_str(), index == i))
                            {
                                index = i;
                                w.Edited("Edit Material", Fields(Section::Materials));
                            }
                        ImGui::EndCombo();
                    }
                    if (index != UINT32_MAX && ImGui::TreeNode("UV transform"))
                    {
                        UI::Property("Scale");
                        w.EditValue(ImGui::DragFloat2("##scale", &uv.scale.x, .01f), "Edit UV Transform",
                                    Section::Materials);
                        UI::Property("Rotation");
                        w.EditValue(ImGui::DragFloat("##angle", &uv.rotation, .01f, 0, 0, "%.3f rad"),
                                    "Edit UV Transform", Section::Materials);
                        UI::Property("Offset");
                        w.EditValue(ImGui::DragFloat2("##offset", &uv.offset.x, .01f), "Edit UV Transform",
                                    Section::Materials);
                        if (ImGui::SmallButton("Reset UV transform"))
                        {
                            uv = {};
                            w.Edited("Reset UV Transform", Fields(Section::Materials));
                        }
                        ImGui::TreePop();
                    }
                    ImGui::PopID();
                };
                texture("Base color", m.baseColorTexture, m.baseColorUV);
                texture("Emission", m.emissiveTexture, m.emissiveUV);
                texture("Normal", m.normalTexture, m.normalUV);
                texture("Metal / roughness", m.metallicRoughnessTexture, m.metallicRoughnessUV);
                texture("Transmission", m.transmissionTexture, m.transmissionUV);
                texture("Specular", m.specularTexture, m.specularUV);
                texture("Specular tint", m.specularColorTexture, m.specularColorUV);
                texture("Anisotropy", m.anisotropyTexture, m.anisotropyUV);
                texture("Sheen", m.sheenColorTexture, m.sheenColorUV);
                texture("Sheen roughness", m.sheenRoughnessTexture, m.sheenRoughnessUV);
                texture("Clearcoat", m.clearcoatTexture, m.clearcoatUV);
                texture("Coat roughness", m.clearcoatRoughnessTexture, m.clearcoatRoughnessUV);
                ImGui::TreePop();
            }
            ImGui::PopID();
        }

        void MaterialProperties(Workspace& w, Sections& sections, bool sceneMaterials = false)
        {
            Vector<int> slots(GLOBAL_ALLOC);
            const int selected = w.selection.PrimaryNode();
            for (auto const& instance : w.scene->instances)
                if (instance.node == selected && std::find(slots.begin(), slots.end(), instance.material) == slots.end())
                    slots.push_back(instance.material);
            if ((!sceneMaterials && slots.empty()) || w.scene->materials.empty())
                return;
            if (w.activeMaterial < 0 ||
                (!sceneMaterials && std::find(slots.begin(), slots.end(), w.activeMaterial) == slots.end()))
                w.activeMaterial = slots.empty() ? 0 : slots.front();
            if (sections.Show("Material", "surface base color metallic roughness emissive emission HDR exposure normal "
                                          "shader principled face culling double-sided transmission ior specular sheen clearcoat "
                                          "subsurface anisotropy hair Chiang beta alpha mode stochastic blended additive discard "
                                          "cutoff unlit cuticle tilt textures UV "
                                          "transform offset scale rotation"))
                MaterialControls(w, {slots.data(), slots.size()}, sceneMaterials);
            bool hair = w.scene->materials[w.activeMaterial].shaderBlockID == 1;
            if (sections.Show("Material presets", hair ? "hair color swatches blond brown black auburn red gray white"
                                                       : "principled matte plastic rubber glass gold copper brushed "
                                                         "steel car paint ceramic satin wax skin"))
                w.DrawMaterialPresets();
        }

        void VolumeProperties(Workspace& w, SceneVolume& volume, Sections& sections)
        {
            if (sections.Show("Volume", "medium density scattering albedo anisotropy phase emission radiance self shadowing"))
            {
                auto& m = volume.medium;
                UI::Property("Density scale");
                w.EditValue(
                    ImGui::DragFloat("##density", &m.densityScale, .01f, 0, 1e6f, "%.3f", ImGuiSliderFlags_AlwaysClamp),
                    "Edit Volume", Section::Volumes);
                UI::Property("Self Shadowing");
                w.EditValue(ImGui::Checkbox("##selfShadowing", &m.selfShadowing), "Edit Volume", Section::Volumes);
                ImGui::SetItemTooltip("Attenuate direct light through this volume when shading its own fog. "
                                      "Useful for dense clouds and smoke. Other shadow casters are unaffected.");
                UI::Property("Scattering albedo");
                w.EditValue(ImGui::ColorEdit3("##albedo", &m.albedo.x, ImGuiColorEditFlags_Float), "Edit Volume",
                            Section::Volumes);
                UI::Property("Anisotropy");
                w.EditValue(
                    ImGui::SliderFloat("##phase", &m.anisotropy, -.99f, .99f, "%.2f", ImGuiSliderFlags_AlwaysClamp),
                    "Edit Volume", Section::Volumes);
                UI::Property("Emission");
                if (ImGui::ColorEdit3("##emission", &m.emissionColor.x,
                                      ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float))
                {
                    m.emissionColor = max(m.emissionColor, float3(0));
                    w.Edited("Edit Volume", Fields(Section::Volumes));
                }
                ImGui::SetItemTooltip("Linear RGB radiance per unit optical depth");
            }
            bool generated = volume.source.empty();
            if (!sections.Show(generated ? "Density grid" : "Density bake",
                               generated ? "uniform generated dimensions peak density"
                                         : "NanoVDB source grid resolution dimensions peak density rebake"))
                return;
            UI::Property("Source");
            ImGui::TextWrapped("%s", generated ? "Generated" : volume.source.c_str());
            UI::Property(generated ? "Grid" : "Baked grid");
            ImGui::Text("%s (%u x %u x %u)", volume.bakedGrid.empty() ? "(unnamed)" : volume.bakedGrid.c_str(),
                        volume.density->GetWidth(), volume.density->GetHeight(), volume.density->GetDepth());
            UI::Property("Peak density");
            ImGui::Text("%.5g", volume.medium.maxDensity);
            if (volume.grids.empty() || w.game)
                return;
            UI::Property("Source grid");
            auto gridName = [&](int i) { return volume.grids[i].empty() ? "(unnamed)" : volume.grids[i].c_str(); };
            if (ImGui::BeginCombo("##grid", gridName(volume.grid)))
            {
                for (int i = 0; i < int(volume.grids.size()); ++i)
                    if (ImGui::Selectable(gridName(i), volume.grid == i))
                    {
                        volume.grid = i;
                        w.Edited("Edit Volume Bake", Fields(Section::Volumes));
                    }
                ImGui::EndCombo();
            }
            UI::Property("Max dimension");
            w.EditValue(ImGui::InputInt("##resolution", &volume.maxResolution), "Edit Volume Bake", Section::Volumes);
            volume.maxResolution = std::clamp(volume.maxResolution, 0, 2048);
            ImGui::SetItemTooltip("Longest edge in voxels. Zero uses native spacing.");
            if (ImGui::Button("Rebake from source"))
                w.RebakeVolume(volume);
        }

        void ScriptProperties(Workspace& w, Sections& sections)
        {
            auto ctx = w.ScriptState();
            const auto& node = ctx.scene.nodes[ctx.selected];
            Vector<PanelItem> items(GLOBAL_ALLOC);
            ScriptPackage* owner = nullptr;
            int clicked = -1;
            for (auto& [id, package] : w.scripts.Packages())
            {
                auto inspectors = package->Inspectors();
                for (size_t i = 0; i < inspectors.size(); ++i)
                {
                    const auto& inspector = inspectors[i];
                    if (inspector.faulted || node.tag != inspector.tag)
                        continue;
                    String diagnostic;
                    if (!package->DescribeInspector(i, ctx, items, diagnostic))
                    {
                        LOG(Editor, LogError, "{}", diagnostic);
                        continue;
                    }
                    bool matches = sections.Matches(inspector.title.c_str(), "") ||
                        std::ranges::any_of(items,
                                            [&](const PanelItem& item)
                                            {
                                                const char* label = item.command >= 0
                                                    ? package->Commands()[item.command].title.c_str()
                                                    : item.text.c_str();
                                                return sections.Matches(label, "");
                                            });
                    auto title = Format("{}###LuaInspector/{}/{}/{}", inspector.title, package->Entry(), inspector.id,
                                        node.documentID);
                    if (sections.ShowMatched(title.c_str(), matches, true))
                    {
                        ImGui::BeginDisabled(bool(w.game));
                        int command = w.DrawScriptItems(*package, items);
                        ImGui::EndDisabled();
                        if (command >= 0)
                        {
                            owner = package.get();
                            clicked = command;
                        }
                    }
                }
            }
            sections.EndSection();
            if (owner)
                w.RunScript(*owner, size_t(clicked));
        }

        void ProbeMeshProperties(Scene const& scene, SceneMeshInstance const& instance)
        {
            auto const& mesh = scene.meshes[instance.mesh];
            if (mesh.source->curve || mesh.Deformable())
            {
                ImGui::TextDisabled("%s", mesh.source->curve ? "Curves are excluded from APV." :
                                    "Deformable meshes are excluded from APV.");
                return;
            }
            auto info = scene.gpu ? scene.gpu->MeshTopology(mesh.geometry) : nullptr;
            if (!info)
            {
                ImGui::TextDisabled("Topology unavailable");
                return;
            }
            if (!instance.contributeGI) ImGui::TextDisabled("Excluded from baked GI");
            auto cull = scene.materials[instance.material].cullMode;
            ImGui::TextDisabled("LOD 0 components   /   %s", cull == GSCullMode::None ? "Two-sided" :
                                cull == GSCullMode::Front ? "Cull front" : "Cull back");
            if (auto n = info->Count(MeshShell::Closed))
                ImGui::TextWrapped("Closed  %u   Backfaces count as solid exits.", n);
            if (auto n = info->Count(MeshShell::Inverted))
                ImGui::TextWrapped("Inverted  %u   APV reverses the shell for placement and guiding.", n);
            if (auto n = info->Count(MeshShell::Open))
                ImGui::Text("Open  %u", n);
            if (auto n = info->Count(MeshShell::Ambiguous))
                ImGui::Text("Ambiguous  %u", n);
            if (info->Count(MeshShell::Open) || info->Count(MeshShell::Ambiguous))
                ImGui::TextWrapped("%s", cull == GSCullMode::None ?
                    "Open and ambiguous surfaces block rays on both sides without marking probes inside." :
                    "Open and ambiguous backfaces count at half weight and cannot serve as solid exits.");
            if (info->boundaryEdges) ImGui::Text("Boundary edges  %u", info->boundaryEdges);
            if (info->nonManifoldEdges) ImGui::Text("Non-manifold edges  %u", info->nonManifoldEdges);
            if (info->windingConflicts) ImGui::Text("Winding conflicts  %u", info->windingConflicts);
            if (info->degenerateTriangles) ImGui::Text("Degenerate triangles  %u", info->degenerateTriangles);
        }

        void ObjectProperties(Workspace& w, Sections& sections)
        {
            const int selected = w.selection.PrimaryNode();
            if (selected < 0)
            {
                ImGui::TextDisabled("Select an object in the scene.");
                return;
            }
            auto& n = w.scene->nodes[selected];
            bool body = w.game && w.game->session.HasBody(selected);
            if (w.game && !body && sections.Show("World transform", "position rotation scale", false))
            {
                auto world = n.OriginWorld();
                auto vectorRow = [](const char* label, float3 value)
                {
                    UI::Property(label);
                    ImGui::Text("%.2f   %.2f   %.2f", value.x, value.y, value.z);
                };
                vectorRow("Position", float3(world[3]));
                float3 lengths{length(float3(world[0])), length(float3(world[1])), length(float3(world[2]))};
                mat4 basis(1);
                for (int axis = 0; axis < 3; ++axis)
                    basis[axis] = lengths[axis] > 0.f ? world[axis] / lengths[axis] : float4(0);
                if (std::abs(determinant(mat3(basis))) > std::numeric_limits<float>::epsilon())
                {
                    auto transform = Transform::FromMatrix(basis);
                    vectorRow("Rotation", degrees(eulerAngles(transform.rotation)));
                    vectorRow("Scale", transform.scale * lengths);
                }
                else
                {
                    UI::Property("Rotation");
                    ImGui::TextDisabled("Undefined");
                    vectorRow("Scale", lengths);
                }
            }
            if (sections.Show(body ? "World transform" : "Transform", "position rotation scale"))
            {
                float3 parentOrigin = body || n.parent < 0 ? float3(0) : w.scene->nodes[n.parent].origin;
                auto transform = body ? Transform::FromMatrix(n.OriginWorld())
                                      : n.AtOrigin(w.game ? n.pose : n.rest, parentOrigin);
                UI::Property("Position");
                bool edited = ImGui::DragFloat3("##position", &transform.position.x, .015f, 0, 0, "%.2f");
                UI::Property("Rotation");
                float3 angles = degrees(eulerAngles(transform.rotation));
                if (ImGui::DragFloat3("##rotation", &angles.x, .25f, 0, 0, "%.1f"))
                {
                    transform.rotation = quat(radians(angles));
                    edited = true;
                }
                UI::Property("Scale");
                ImGui::BeginDisabled(body);
                edited |= ImGui::DragFloat3("##scale", &transform.scale.x, .01f, 0, 0, "%.2f");
                ImGui::EndDisabled();
                if (body) ImGui::SetItemTooltip("The collider shape is fixed for this Play session.");
                if (edited)
                {
                    if (w.game)
                        w.SetPlayTransform(selected, transform, parentOrigin);
                    else
                    {
                        w.BeginTransform(selected, "Transform Object");
                        n.SetRestAtOrigin(transform, parentOrigin);
                    }
                }
            }
            if (!n.shapeKeys.empty() && sections.Show("Shape Keys", "morph blend shapes weights expression"))
                ShapeKeyControls(w, n);
            for (auto& volume : w.scene->volumes)
                if (volume.node == selected)
                    VolumeProperties(w, volume, sections);
            const auto count = std::ranges::count(w.scene->instances, selected, &SceneMeshInstance::node);
            if (count && sections.Show("Baked lighting", "contribute baked GI probes lightmap mesh APV topology shell winding"))
            {
                const auto enabled = std::ranges::count_if(w.scene->instances, [&](auto& mesh)
                    { return mesh.node == selected && mesh.contributeGI; });
                bool all = enabled == count;
                ImGui::PushID("meshGI");
                ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, enabled && !all);
                if (ImGui::Checkbox("Contribute to baked GI", &all))
                {
                    for (auto& mesh : w.scene->instances)
                        if (mesh.node == selected)
                            mesh.contributeGI = all;
                    w.Edited("Set Mesh GI Contribution", Fields(Section::Instances));
                }
                ImGui::PopItemFlag();
                ImGui::SetItemTooltip("Include this object's meshes in baked shadows, emission and bounce lighting. "
                                      "Disabled meshes also skip lightmap packing. Realtime visibility is unchanged.");
                if (ImGui::TreeNode("APV mesh topology"))
                {
                    int slot = 0;
                    for (auto const& mesh : w.scene->instances)
                    {
                        if (mesh.node != selected) continue;
                        if (count > 1)
                        {
                            ImGui::Separator();
                            ImGui::Text("%d  /  %s", ++slot, w.scene->materialNames[mesh.material].c_str());
                        }
                        ProbeMeshProperties(*w.scene, mesh);
                    }
                    ImGui::TreePop();
                }
                if (count > 1 && ImGui::TreeNode("Individual meshes"))
                {
                    int slot = 0;
                    for (auto& mesh : w.scene->instances)
                    {
                        if (mesh.node != selected)
                            continue;
                        ++slot;
                        auto label = Format("{}  /  {}", slot, w.scene->materialNames[mesh.material]);
                        w.EditValue(ImGui::Checkbox(label.c_str(), &mesh.contributeGI),
                                    "Set Mesh GI Contribution", Section::Instances);
                    }
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
            MaterialProperties(w, sections);
            for (int index = 0; index < int(w.scene->cameras.size()); ++index)
            {
                auto& camera = w.scene->cameras[index];
                if (camera.node != selected)
                    continue;
                if (sections.Show("Camera", projectionSearch) && SceneProjectionProperties(camera))
                    w.CameraEdited(index, nullptr, false);
                if (sections.Show("Physical lens", lensSearch) && PhysicalLensProperties(w, camera.lens, w.View(w.ActiveView()), index))
                    w.CameraEdited(index, nullptr, true);
            }
            for (auto& item : w.scene->lights)
            {
                if (item.node != selected ||
                    !sections.Show("Light",
                                   "type color power intensity scale shadows radius angular diameter cone area two sided normalize contribute baked GI"))
                    continue;
                auto& l = item.light;
                int type = int(l.flags & kGSLightTypeMask) - 1;
                UI::Property("Type");
                if (ImGui::Combo("##type", &type, lightNames + 1, 5))
                {
                    item.SetType(type + 1);
                    w.Edited("Edit Light", Fields(Section::Lights));
                }
                UI::Property("Color");
                w.EditValue(ImGui::ColorEdit3("##color", &l.color.x, ImGuiColorEditFlags_Float), "Edit Light",
                            Section::Lights);
                w.EditValue(UI::LightPower("Power", l.power), "Edit Light", Section::Lights);
                UI::Property("Intensity scale");
                w.EditValue(ImGui::DragFloat("##intensityScale", &item.intensityScale, .01f, 0.f, FLT_MAX,
                                             "%.2fx", ImGuiSliderFlags_AlwaysClamp), "Set Intensity Scale", Section::Lights);
                auto kind = l.flags & kGSLightTypeMask;
                if (kind == kGSLightTypeDirectional)
                {
                    UI::Property("Angular diameter");
                    w.EditValue(ImGui::SliderAngle("##size", &l.params.x, 0, 180), "Edit Light", Section::Lights);
                }
                if (kind == kGSLightTypePoint || kind == kGSLightTypeSpot)
                {
                    UI::Property("Radius");
                    w.EditValue(ImGui::DragFloat("##radius", &l.params.x, .01f, 0.f, 100.f), "Edit Light",
                                Section::Lights);
                }
                if (kind == kGSLightTypeSpot)
                {
                    float inner = degrees(std::acos(std::clamp(l.params.y, -1.f, 1.f))),
                          outer = degrees(std::acos(std::clamp(l.params.z, -1.f, 1.f)));
                    UI::Property("Inner cone");
                    if (ImGui::SliderFloat("##inner", &inner, 0, outer))
                    {
                        l.params.y = std::cos(radians(inner));
                        w.Edited("Edit Light", Fields(Section::Lights));
                    }
                    UI::Property("Outer cone");
                    if (ImGui::SliderFloat("##outer", &outer, inner, 90))
                    {
                        l.params.z = std::cos(radians(outer));
                        w.Edited("Edit Light", Fields(Section::Lights));
                    }
                }
                if (kind == kGSLightTypeDisk || kind == kGSLightTypeRect)
                {
                    UI::Property("Half extents");
                    w.EditValue(ImGui::DragFloat2("##size", &l.params.x, .01f, .001f, 100.f), "Edit Light",
                                Section::Lights);
                    w.EditValue(Flag("Two-sided", l.flags, GSLightFlagsBits::TwoSided), "Edit Light", Section::Lights);
                    w.EditValue(ImGui::Checkbox("Normalize power", &item.normalizePower), "Edit Light",
                                Section::Lights);
                }
                w.EditValue(Flag("Cast shadows", l.flags, GSLightFlagsBits::UseShadow), "Edit Light", Section::Lights);
                w.EditValue(ImGui::Checkbox("Contribute to baked GI", &item.contributeGI),
                            "Set Light GI Contribution", Section::Lights);
                ImGui::SetItemTooltip("Include this light in probe and lightmap bakes. Realtime lighting is unchanged.");
            }
            if (w.scene->ProbeIndex(selected) >= 0 &&
                sections.Show("Probe Volume",
                              "baked irradiance preview spacing bounds minimum maximum detail subdivision SH atlas visibility"))
                w.DrawProbeComponent(selected);
            if (sections.Show("Visibility", "visible frame selected align selected to view move to view keep rotation"))
            {
                bool visible = n.visible;
                bool mixed = false;
                HierarchyRow row{HierarchyRow::Node, selected};
                w.selection.ForVisibilityTargets(row, [&](int i) { mixed |= w.scene->nodes[i].visible != visible; });
                ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, mixed);
                if (ImGui::Checkbox("Visible", &visible))
                    w.SetRowVisibility(row, mixed || visible);
                ImGui::PopItemFlag();
                if (ImGui::Button("Frame selected"))
                    w.FrameSelected();
                ImGui::BeginDisabled(!w.CanAlignSelectedToView());
                if (ImGui::Button(w.keepObjectRotation ? "Move to View" : "Align Selected to View"))
                    w.AlignSelectedToView(w.keepObjectRotation);
                ImGui::EndDisabled();
                ImGui::Checkbox("Keep rotation", &w.keepObjectRotation);
                ImGui::SetItemTooltip("Use Move to View to copy only the camera position.");
            }
            if (sections.Show("Components",
                              "armature root bone animator timeline physics collider rigid body lua behaviour script "
                              "probe volume reflection probe fit scene fit selection box center size capture preview GGX mip"))
                w.DrawAttachments(n.documentID);
        }
    } // namespace

    void Workspace::Inspect(PropertiesTab tab)
    {
        if (pinnedView == -1)
            propertiesTab = tab;
    }

    void Workspace::DrawInspector()
    {
        if (!UI::BeginPanel("Inspector"))
        {
            ImGui::End();
            return;
        }
        const bool cameraContext = propertiesTab == PropertiesTab::Render || propertiesTab == PropertiesTab::Camera;
        if (ImGui::BeginMenuBar())
        {
            ImGui::TextUnformatted(PSI_LIST_ALT "  Properties");
            if (ImGui::GetContentRegionAvail().x > UI::Pixels(90))
            {
                ImGui::SetNextItemWidth(-UI::Pixels(cameraContext ? 33 : 8));
                ImGui::InputTextWithHint("##search", "Search properties", propertySearch.data(), propertySearch.size());
            }
            if (cameraContext)
            {
                ImGui::PushStyleColor(
                    ImGuiCol_Text,
                    ImGui::GetStyleColorVec4(pinnedView == -1 ? ImGuiCol_TextDisabled : ImGuiCol_CheckMark));
                if (ImGui::SmallButton(PSI_PUSHPIN))
                    pinnedView = pinnedView == -1 ? ActiveView() : -1;
                ImGui::PopStyleColor();
                ImGui::SetItemTooltip("%s", pinnedView == -1 ? "Pin this camera" : "Unpin camera");
            }
            ImGui::EndMenuBar();
        }
        const char* names[] = {"Render", "Camera", "Environment", "Object", "Material", "Animation", "Asset"};
        const char* icons[] = {PSI_PICTURE, PSI_CAMERA, PSI_GLOBE, PSI_ARCHIVE, PSI_ADJUST, PSI_PLAY_CIRCLE, PSI_FOLDER_OPEN_ALT};
        float side = UI::Pixels(32);
        if (ImGui::BeginChild("Context rail", {side, 0}, 0, ImGuiWindowFlags_NoScrollbar))
        {
            for (int i = 0; i < IM_ARRAYSIZE(names); i++)
            {
                bool active = propertiesTab == PropertiesTab(i);
                ImGui::PushStyleColor(ImGuiCol_Button,
                                      ImGui::GetStyleColorVec4(active ? ImGuiCol_Header : ImGuiCol_ChildBg));
                ImGui::PushStyleColor(ImGuiCol_Text,
                                      ImGui::GetStyleColorVec4(active ? ImGuiCol_CheckMark : ImGuiCol_TextDisabled));
                if (ImGui::Button(icons[i], {side, side}))
                {
                    propertiesTab = PropertiesTab(i);
                    if (propertiesTab != PropertiesTab::Render && propertiesTab != PropertiesTab::Camera)
                        pinnedView = -1;
                }
                ImGui::PopStyleColor(2);
                ImGui::SetItemTooltip("%s properties", names[i]);
            }
        }
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_WindowBg));
        if (ImGui::BeginChild("Property pages", {0, 0}))
        {
            int view = pinnedView == -1 ? ActiveView() : pinnedView;
            const int selected = selection.PrimaryNode();
            const char* context = View(view).name.c_str();
            if (propertiesTab == PropertiesTab::Asset) context = "Project";
            if (propertiesTab == PropertiesTab::Object)
                context = selected < 0 ? scene->name.c_str() : scene->nodes[selected].name.c_str();
            if (propertiesTab == PropertiesTab::Animation || propertiesTab == PropertiesTab::Material ||
                propertiesTab == PropertiesTab::Environment)
                context = scene->name.c_str();
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%s  /  %s", context, names[int(propertiesTab)]);
            if (game && propertiesTab != PropertiesTab::Asset)
            {
                ImGui::SameLine();
                ImGui::TextDisabled("(Play)");
                ImGui::SetItemTooltip("Stop restores the scene and camera settings from before Play.");
            }
            ImGui::Separator();
            ImGui::PushID(int(propertiesTab));
            ImGui::PushID(propertySearch[0] ? "filtered" : "all sections");
            ImGui::PushID(game ? "Play session" : "Document");
            ImGui::BeginDisabled(game && still);
            Sections sections{propertySearch.data()};
            switch (propertiesTab)
            {
            case PropertiesTab::Asset:
                DrawAssetProperties();
                sections.found = true;
                break;
            case PropertiesTab::Render:
                RenderProperties(*this, view, sections);
                break;
            case PropertiesTab::Camera:
                CameraProperties(*this, View(view), sections);
                break;
            case PropertiesTab::Environment:
                EnvironmentProperties(*this, sections);
                break;
            case PropertiesTab::Object:
                ObjectProperties(*this, sections);
                if (selection.PrimaryNode() >= 0)
                    ScriptProperties(*this, sections);
                break;
            case PropertiesTab::Material:
                MaterialProperties(*this, sections, true);
                break;
            case PropertiesTab::Animation:
                DrawAnimationMount(PanelMount::AnimationProperties);
                sections.found = true;
                break;
            }
            sections.EndSection();
            ImGui::EndDisabled();
            if (propertySearch[0] && !sections.found)
                ImGui::TextDisabled("No matching sections.");
            ImGui::PopID();
            ImGui::PopID();
            ImGui::PopID();
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
        ImGui::End();
    }
} // namespace Editor
