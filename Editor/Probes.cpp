#include "Style.hpp"
#include <Core/UUID.hpp>
#include <Resource/Precompute.hpp>
#include <Fonts/PlexSansIcon.h>
#include <stb_image_write.h>
#include "Workspace.hpp"
#include "SceneJob.hpp"

namespace Editor
{
    namespace
    {
        template <bool save>
        void SDLCALL ProbePath(void* document, char const* const* files, int)
        {
            if (!files || !*files)
                return;
            SDL_Event e{};
            e.type = SDL_EVENT_USER;
            e.user.code = save ? saveProbeEvent : loadProbeEvent;
            e.user.data1 = SDL_strdup(*files);
            e.user.data2 = document;
            if (!SDL_PushEvent(&e))
                SDL_free(e.user.data1);
        }

        void SDLCALL ReflectionHDRPath(void* document, char const* const* files, int)
        {
            if (!files || !*files)
                return;
            SDL_Event e{};
            e.type = SDL_EVENT_USER;
            e.user.code = exportReflectionEvent;
            e.user.data1 = SDL_strdup(*files);
            e.user.data2 = document;
            if (!SDL_PushEvent(&e))
                SDL_free(e.user.data1);
        }

        const char* ProbeBakeMode(FProbeVolume const& field)
        {
            if (field.transfer.empty())
                return "Static";
            return field.sun.empty() ? "PRT sky" : "PRT sky and sun";
        }

        void ProbeSunControl(Workspace& w)
        {
            auto& scene = *w.scene;
            auto source = scene.probeSunSource;
            auto nodeID = scene.probeSunNodeID;
            bool map = scene.useEnvironmentMap && scene.environmentMap;
            String label = source == ProbeSunSource::Auto ? "Auto" :
                           source == ProbeSunSource::HDRI ? "HDRI Sun" : "Missing scene node";
            int candidates = 0;
            for (auto const& light : scene.lights)
            {
                if (!scene.IsProbeSun(light)) continue;
                auto const& node = scene.nodes[light.node];
                if (source == ProbeSunSource::SceneNode)
                    label = Format("Scene node / {}", node.name);
                candidates += node.visible;
            }
            if (ImGui::BeginCombo("Sun source", label.c_str()))
            {
                auto choose = [&](ProbeSunSource choice, uint64_t id = 0)
                {
                    scene.probeSunSource = choice;
                    scene.probeSunNodeID = id;
                    if (choice == ProbeSunSource::HDRI && scene.environmentSunMode == EnvironmentSunMode::Off)
                        scene.environmentSunMode = EnvironmentSunMode::Auto;
                    w.environmentFailed = false;
                    w.Edited("Choose APV Sun", Fields(Section::Settings));
                };
                if (ImGui::Selectable("Auto", source == ProbeSunSource::Auto))
                    choose(ProbeSunSource::Auto);
                ImGui::SetItemTooltip("Use a single contributing directional light, or the extracted sun if there are no directionals.");
                ImGui::BeginDisabled(!map);
                if (ImGui::Selectable("HDRI Sun", source == ProbeSunSource::HDRI))
                    choose(ProbeSunSource::HDRI);
                ImGui::EndDisabled();
                ImGui::SetItemTooltip("Use the HDRI azimuth for sun bounce. Enables extraction if off. "
                                      "Authored directionals still light the scene.");
                ImGui::SeparatorText("Scene nodes");
                bool any = false;
                for (auto const& light : scene.lights)
                {
                    if ((light.light.flags & kGSLightTypeMask) != kGSLightTypeDirectional) continue;
                    any = true;
                    auto const& node = scene.nodes[light.node];
                    ImGui::PushID(light.node);
                    ImGui::BeginDisabled(!light.contributeGI || !node.visible || !node.documentID);
                    if (ImGui::Selectable(node.name.c_str(), source == ProbeSunSource::SceneNode && nodeID == node.documentID))
                        choose(ProbeSunSource::SceneNode, node.documentID);
                    ImGui::EndDisabled();
                    if (!light.contributeGI || !node.visible)
                        ImGui::SetItemTooltip("Make this light visible and enable Contribute to baked GI.");
                    ImGui::PopID();
                }
                if (!any) ImGui::TextDisabled("No directional lights");
                ImGui::EndCombo();
            }
            bool hdri = source == ProbeSunSource::HDRI ||
                        (map && scene.ProbeUsesHDRISun() && scene.SunSettings().mode != EnvironmentSunMode::Off);
            if (hdri)
            {
                w.environmentPreview = true;
                if (!map || scene.environmentSunMode == EnvironmentSunMode::Off)
                    ImGui::TextWrapped("Enable an HDRI and Sun extraction in Environment.");
                else if (!w.environmentHandles.specular.IsValid() || scene.SunSettings() != scene.publishedSunSettings)
                    ImGui::TextDisabled("Preparing the HDRI sun...");
                else if (scene.environmentSun.diameter <= 0)
                    ImGui::TextWrapped("No compact sun detected. Check Sun extraction in Environment.");
                else
                {
                    w.EditValue(ImGui::SliderFloat("HDRI azimuth", &scene.environmentAzimuth, -360, 360, "%.1f deg",
                                                   ImGuiSliderFlags_AlwaysClamp),
                                "Rotate HDRI", Section::Settings);
                    ImGui::SetItemTooltip("Rotates the sky and its sun together at constant elevation.");
                }
            }
            else if (scene.probes.sunHalfArc > 0 && candidates != 1)
                ImGui::TextWrapped("Select one visible directional node that contributes to baked GI, or HDRI Sun.");
        }

        float* ProbeViewExposure(CameraView& view)
        {
            if (view.pipeline != Pipeline::Raster || view.display != Display::Rendered)
                return nullptr;
            switch (view.config.probeDebug)
            {
            case 0: return &view.probeLitEV;
            case 4: return &view.probeIrradianceEV;
            case 5: return &view.probeBakeEV;
            default: return nullptr;
            }
        }

        void DrawProbeExposure(CameraView& view)
        {
            auto* ev = ProbeViewExposure(view);
            if (!ev)
                return;
            if (view.config.probeDebug == 0)
                ProbeExposureSlider("Lit preview", *ev,
                                    "Offset this viewport after metering. Play and still renders keep the camera exposure.");
            else
                ProbeExposureSlider(probeViewNames[view.config.probeDebug], *ev,
                                    "Expose this probe view independently of the camera.");
        }

        void SphereExposure(float& ev)
        {
            ProbeExposureSlider("Sphere exposure", ev,
                                "Expose irradiance on probe spheres only. Diagnostics and rims keep their colors.");
        }

        void DrawSubdivision(ProbeRegion& region, float spacing)
        {
            constexpr const char* levels = "Base\0" "3x\0" "9x\0";
            UI::Property("Minimum detail");
            if (ImGui::Combo("##minLevel", &region.minLevel, levels))
                region.maxLevel = std::max(region.minLevel, region.maxLevel);
            ImGui::SetItemTooltip("Reserve this subdivision for every intersecting cell before adaptive placement.");
            UI::Property("Maximum detail");
            if (ImGui::Combo("##maxLevel", &region.maxLevel, levels))
                region.minLevel = std::min(region.minLevel, region.maxLevel);
            ImGui::SetItemTooltip("Allow adaptive placement up to this level. The finer request wins in overlaps.");
            auto step = [spacing](int level) { return spacing / (level == 2 ? 9 : level == 1 ? 3 : 1); };
            ImGui::TextDisabled("Spacing    %.3f to %.3f m", step(region.minLevel), step(region.maxLevel));
        }

        bool BakePresetButtons(SceneProbes& region)
        {
            static constexpr ProbeBakePreset presets[] = {
                ProbePresets::Open, ProbePresets::Balanced, ProbePresets::Exhaustive};
            auto showTooltip = [](int i) {
                auto const& preset = presets[i];
                ImGui::SetItemTooltip("%u gather paths and %u initial training paths per probe.\n"
                                      "Train until %u%% of mapped probes meet %.1f%% RSE or %.2g absolute error.",
                                      preset.gather, preset.initialTraining, preset.requiredPercent,
                                      100.f * preset.targetRSE, preset.absoluteTolerance);
            };
            auto current = std::ranges::find_if(presets, [&](auto const& preset) { return preset.Matches(region); });
            int selected = current == std::end(presets) ? -1 : int(current - presets);
            if (!UI::ModeButtons("Sampling preset", selected, {presets[0].name, presets[1].name, presets[2].name}, showTooltip))
                return false;
            presets[selected].Apply(region);
            return true;
        }
    } // namespace

    FProbeGrid FitProbeBounds(SceneData const& scene, FProbeGrid grid)
    {
        if (!grid.ValidAxes())
            return grid;
        auto box = VisibleMeshBounds(scene, mat4(inverse(grid.axes)));
        if (!box.IsValid())
            return {float3(-1), float3(1), grid.counts, grid.axes};
        float3 margin = std::max(.01f, length(box.max - box.min) * .01f) / grid.FaceDistances();
        return {box.min - margin, box.max + margin, grid.counts, grid.axes};
    }

    ProbeBakeSettings ProbeSettings(SceneProbes const& settings, SceneProbeLayout const& layout)
    {
        return {.grid = layout.grid,
                .regions = layout.regions,
                .samples = settings.samples,
                .targetGatherRSE = settings.adaptiveGather ? settings.targetGatherRSE : 0.f,
                .maxGatherSamples = settings.maxGatherSamples,
                .guide = settings.guide,
                .trainingSamples = settings.trainingSamples,
                .adaptiveTraining = settings.adaptiveTraining,
                .stopAtCacheRSE = settings.stopAtCacheRSE,
                .requiredConvergence = settings.perProbeRSE ? settings.requiredConvergence : 0u,
                .initialTrainingSamples = settings.initialTrainingSamples,
                .maxCellSamples = settings.maxCellSamples,
                .targetCacheRSE = settings.targetCacheRSE,
                .absoluteTrainingTolerance = settings.absoluteTrainingTolerance,
                .bounces = settings.bounces,
                .visibility = settings.visibility,
                .adaptive = layout.levels > 0,
                .adaptiveSampling = settings.adaptiveSampling,
                .precomputeRadianceTransfer = settings.precomputeRadianceTransfer,
                .surfaceCache = settings.surfaceCache,
                .lightSamplerMode = settings.lightSamplerMode,
                .subdivisionLevels = uint32_t(layout.levels),
                .sunHalfArc = settings.sunHalfArc};
    }

    ProbeRegion& Workspace::SelectedProbe()
    {
        auto& regions = scene->probeRegions;
        selectedProbe = regions.empty() ? 0 : std::min(selectedProbe, regions.size() - 1);
        return regions.empty() ? draftProbe : regions[selectedProbe];
    }

    void Workspace::RecordProbeEdit(char const* label)
    {
        if (scene->probeRegions.empty())
        {
            scene->CreateProbeOwner(draftProbe);
            scene->probeRegions.push_back(draftProbe);
            draftProbe = {};
            Edited(label, allFields);
            return;
        }
        Edited(label, Fields(Section::Settings));
    }

    void Workspace::AddReflectionProbe(int owner)
    {
        if (!scene || game || still)
            return;
        FinishEdit();
        if (owner < 0)
            owner = AddNode("Reflection Probe");
        auto& node = scene->nodes[owner];
        if (!node.documentID)
            node.documentID = history.AllocateID();
        ScriptComponent probe;
        probe.owner = node.documentID;
        probe.documentID = history.AllocateID();
        probe.type = "ReflectionProbe";
        scene->components.push_back(std::move(probe));
        Edited("Add Reflection Probe", allFields);
        FinishEdit();
    }

    void Workspace::DrawReflectionProbe(ScriptComponent& component)
    {
        auto& probe = component.reflection;
        auto owner = std::ranges::find(scene->nodes, component.owner, &Node::documentID);
        if (owner == scene->nodes.end())
            return;
        ImGui::BeginDisabled(game || playing || still || lightmapJob || probeBake.Active() || requestProbeBake);
        ImGui::BeginDisabled(!loads.empty());
        UI::ButtonRow fit(2, ImGui::CalcTextSize("Fit selection").x);
        bool fitScene = fit.Button("Fit scene");
        ImGui::SetItemTooltip("Fit all visible meshes plus the blend distance. Keep the capture point fixed.");
        bool fitSelection = fit.Button("Fit selection");
        ImGui::SetItemTooltip("Select meshes or their parents, then Ctrl-click this probe last.\n"
                              "Fit visible meshes plus the blend distance without moving the capture point.");
        if (fitScene || fitSelection)
        {
            FinishEdit();
            if (auto issue = FitReflectionProbe(*scene, *owner, probe, fitSelection ? &selection : nullptr))
                error = issue;
            else
            {
                Edited("Fit Reflection Probe", Fields(Section::Components));
                FinishEdit();
            }
        }
        ImGui::EndDisabled();
        auto size = 2.f * probe.halfSize;
        UI::Property("Box size");
        bool edited = ImGui::DragFloat3("##box", &size.x, .05f, .002f, 1e5f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        if (edited)
            probe.halfSize = .5f * size;
        UI::Property("Box center");
        edited |= ImGui::DragFloat3("##center", &probe.boxCenter.x, .02f);
        UI::Property("Capture offset");
        edited |= ImGui::DragFloat3("##capture", &probe.offset.x, .02f);
        UI::Property("Blend distance");
        edited |= ImGui::DragFloat("##blend", &probe.blend, .02f, 0, 1e5f, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
        UI::Property("APV normalization");
        int mode = int(probe.normalization);
        if (ImGui::Combo("##gain", &mode, "Off\0Attenuate only\0Time of day (up to 4x)\0"))
        {
            probe.normalization = uint32_t(mode);
            edited = true;
        }
        UI::Property("Face size");
        if (ImGui::BeginCombo("##width", Format("{} px", probe.width).c_str()))
        {
            for (uint32_t w : {32u, 64u, 128u, 256u, 512u, 1024u})
                if (ImGui::Selectable(Format("{} px", w).c_str(), w == probe.width))
                {
                    probe.width = w;
                    edited = true;
                }
            ImGui::EndCombo();
        }
        UI::Property("Samples per texel");
        int samples = int(probe.samples);
        if (ImGui::DragInt("##samples", &samples, 1, 1, 4096, "%d", ImGuiSliderFlags_AlwaysClamp))
        {
            probe.samples = uint32_t(samples);
            edited = true;
        }
        if (edited)
            Edited("Edit Reflection Probe", Fields(Section::Components));
        ImGui::BeginDisabled(!owner->visible || !device->GetCapabilities().raytracingInline ||
                             scene->instanceNodes.empty());
        if (ImGui::Button(probe.capture ? "Rebake reflection" : "Bake reflection") &&
            CheckBakeMipBudget("Reflection bake"))
        {
            FinishEdit();
            reflectionBakeTarget = component.documentID;
            reflectionBakeOrigin = probe.Origin(owner->OriginWorld());
            requestProbeBake = true;
            completedTask = nullptr;
            jobTimer.Start();
        }
        ImGui::EndDisabled();
        if (probe.capture)
        {
            ImGui::SameLine();
            if (ImGui::Button("Export HDRI..."))
            {
                static SDL_DialogFileFilter hdrFilter{"Radiance HDR image", "hdr"};
                reflectionExportTarget = component.documentID;
                SDL_ShowSaveFileDialog(ReflectionHDRPath, reinterpret_cast<void*>(uintptr_t(documentGeneration)),
                                       window, &hdrFilter, 1, "reflection.hdr");
            }
            ImGui::SameLine();
            if (ImGui::Button("Clear bake"))
            {
                probe.capture.reset();
                Edited("Clear reflection bake", Fields(Section::Components));
                FinishEdit();
            }
            else if (!probe.MatchesOrigin(owner->OriginWorld()))
                ImGui::TextDisabled("Capture origin moved. Rebake to use this probe.");
        }
        ImGui::EndDisabled();
        if (reflectionBakeTarget == component.documentID)
        {
            UI::TimedProgressBar(ProbeProgress(), ImGui::GetContentRegionAvail().x, ImGui::GetFrameHeight());
            if (ImGui::Button("Cancel reflection bake"))
            {
                requestProbeBake = false;
                CancelProbeBake();
                reflectionBakeTarget = 0;
                jobTimer.Pause();
            }
        }
        probePreview.DrawCapture(*this, &component);
    }

    void Workspace::AdvanceReflectionBake()
    {
        auto c = std::ranges::find(scene->components, reflectionBakeTarget, &ScriptComponent::documentID);
        auto owner = c == scene->components.end() ? scene->nodes.end()
                                                  : std::ranges::find(scene->nodes, c->owner, &Node::documentID);
        if (owner == scene->nodes.end() || !owner->visible || c->type != "ReflectionProbe" ||
            distance(c->reflection.Origin(owner->OriginWorld()), reflectionBakeOrigin) > .001f)
        {
            error = "Reflection capture placement changed during the bake.";
            CancelProbeBake();
            requestProbeBake = false;
        }
        if (requestProbeBake)
        {
            if (dirty)
                return;
            requestProbeBake = false;
            if (PrepareProbeScene())
                probeBake.BeginReflection(device, *pipelineCache, jobs.get(), *probeBakeScene, reflectionBakeOrigin,
                                          c->reflection.width, c->reflection.samples, {}, error);
        }
        if (probeBake.Active() && probeBake.Advance(*probeBakeScene, error))
        {
            if (!probeBake.Complete())
                return;
            auto capture = ConstructShared<FTexture>(GLOBAL_ALLOC, GLOBAL_ALLOC);
            Array<float, 9> reference{};
            if (probeBake.FinishReflection(*capture, reference, jobs.get(), error))
            {
                FinishEdit();
                c->reflection.capture = std::move(capture);
                c->reflection.bakedOrigin = reflectionBakeOrigin;
                c->reflection.referenceSH = reference;
                Edited("Bake Reflection Probe", Fields(Section::Components));
                FinishEdit();
                completedTask = "Reflection bake";
            }
        }
        CancelProbeBake();
        reflectionBakeTarget = 0;
        jobTimer.Pause();
    }

    void Workspace::ExportReflectionHDR(char const* path)
    {
        if (!scene || !path || !*path)
            return;
        auto c = std::ranges::find(scene->components, reflectionExportTarget, &ScriptComponent::documentID);
        if (c == scene->components.end() || c->type != "ReflectionProbe" || !c->reflection.capture)
        {
            error = "Selected reflection probe has no baked capture to export.";
            return;
        }
        auto const& cube = *c->reflection.capture;
        FTexture panorama = ReprojectCubemapToPanorama(cube, 4u * cube.GetWidth(), jobs.get(), GLOBAL_ALLOC);
        char uuid[40];
        auto temporary = Format("{}.{}.tmp", path, FUUID::Generate().Format(uuid, sizeof(uuid)));
        struct Output
        {
            SDL_IOStream* file;
            bool ok;
        } out{SDL_IOFromFile(temporary.c_str(), "wb"), true};
        if (!out.file)
        {
            error = "Could not open destination file for HDRI export.";
            return;
        }
        auto write = [](void* context, void* data, int bytes)
        {
            auto& out = *static_cast<Output*>(context);
            out.ok &= SDL_WriteIO(out.file, data, bytes) == size_t(bytes);
        };
        int encoded = stbi_write_hdr_to_func(write, &out, int(panorama.GetWidth()), int(panorama.GetHeight()), 4,
                                             reinterpret_cast<float const*>(panorama.bytes.data()));
        if (SDL_CloseIO(out.file) && encoded && out.ok && SDL_RenamePath(temporary.c_str(), path))
        {
            completedTask = "HDRI export";
            return;
        }
        SDL_RemovePath(temporary.c_str());
        error = "Could not write Radiance HDR image.";
    }

    void Workspace::AddProbeVolume(int owner)
    {
        if (game || !scene || probeBake.Active() || requestProbeBake)
            return;
        FinishEdit();
        auto& regions = scene->probeRegions;
        if (owner < 0)
        {
            // Follow the same parenting convention as other hierarchy additions.
            Transform pose;
            auto& view = views.at(focused);
            view.ResolveCamera(*scene, pose);
            mat4 world(1);
            world[3] = pose.Matrix()[3] - pose.Matrix()[2] * std::max(.5f, view.distance);
            owner =
                AddNode(Format("Probe Volume {}", regions.size() + 1), selection.PrimaryNode() < 0 ? &world : nullptr);
        }
        if (scene->ProbeIndex(owner) >= 0)
            return;
        auto& node = scene->nodes[owner];
        ProbeRegion local;
        local.node = owner;
        local.name = node.name;
        local.grid.lower = node.origin - float3(2);
        local.grid.upper = node.origin + float3(2);
        if (!regions.empty()) local.minLevel = 1;
        selectedProbe = regions.size();
        regions.push_back(std::move(local));
        showProbeBounds = true;
        editLabel = "Add Probe Volume";
        Edited("Add Probe Volume", allFields);
        FinishEdit();
    }

    void Workspace::RemoveProbeVolume(size_t index)
    {
        FinishEdit();
        auto& regions = scene->probeRegions;
        regions.erase(regions.begin() + index);
        if (regions.empty())
        {
            draftProbe = {};
            scene->probes.field.reset();
        }
        selectedProbe = index ? index - 1 : 0;
        history.Commit(*scene, "Remove Probe Volume", Fields(Section::Settings));
    }

    void Workspace::DrawProbeComponent(int node)
    {
        int index = scene->ProbeIndex(node);
        if (index < 0)
            return;
        auto& region = scene->probeRegions[index];
        auto grid = scene->ProbeWorldGrid(region);
        ImGui::PushID("ProbeComponent");
        ImGui::TextDisabled("Bake size   %.2f x %.2f x %.2f m", grid.upper.x - grid.lower.x,
                            grid.upper.y - grid.lower.y, grid.upper.z - grid.lower.z);
        if (!scene->ProbeVisible(region))
            ImGui::TextDisabled("Hidden");
        else if (!scene->probes.field)
            ImGui::TextDisabled("No bake");
        else if (!scene->ProbeGridMatches())
            ImGui::TextWrapped("Placement changed. Rebake to update the lighting.");
        else
            ImGui::Text("Scene bake    %zu probes, %zu bricks", scene->probes.field->probes.size(),
                        scene->probes.field->bricks.size());

        auto locked = [&] { return game || still || probeBake.Active() || requestProbeBake || !loads.empty(); };
        ImGui::BeginDisabled(locked());
        auto before = region;
        float3 size = region.grid.upper - region.grid.lower;
        float3 offset = region.grid.axes * (.5f * (region.grid.lower + region.grid.upper)) - scene->nodes[node].origin;
        UI::Property("Local size");
        bool resize = ImGui::DragFloat3("##size", &size.x, .02f, .001f, 100000.f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
        UI::Property("Offset");
        if (ImGui::DragFloat3("##offset", &offset.x, .02f, 0, 0, "%.3f") || resize)
        {
            auto center = inverse(region.grid.axes) * (scene->nodes[node].origin + offset);
            region.grid.lower = center - .5f * size;
            region.grid.upper = center + .5f * size;
        }
        DrawSubdivision(region, scene->probes.spacing);
        if (region != before)
            RecordProbeEdit("Edit Probe Volume");
        selectedProbe = size_t(index);
        constexpr const char* settings = "Bake settings";
        UI::ButtonRow actions(2, ImGui::CalcTextSize(settings).x);
        ImGui::BeginDisabled(!CanBakeProbes());
        if (actions.Button("Bake scene"))
            RequestProbeBake();
        ImGui::EndDisabled();
        if (actions.Button(settings))
        {
            showProbes = true;
            ImGui::SetWindowCollapsed("Diffuse probes", false);
            ImGui::SetWindowFocus("Diffuse probes");
        }
        ImGui::EndDisabled();
        probePreview.DrawField(*this);
        ImGui::BeginDisabled(locked());
        if (ImGui::Button("Remove component"))
            RemoveProbeVolume(size_t(index));
        ImGui::EndDisabled();
        ImGui::PopID();
    }

    void Workspace::ProbeFile(const char* path, bool save)
    {
        if (!scene || !loads.empty() || game || probeBake.Active())
            return;
        if (save)
        {
            auto& activeProbes = scene->probes.field;
            if (!activeProbes || !SaveProbeVolume(path, *activeProbes))
                error = Format("Could not save probes to {}", path);
            return;
        }
        FProbeVolume loaded;
        if (LoadProbeVolume(path, loaded))
        {
            pendingProbes.emplace(std::move(loaded));
            importingProbe = true;
        }
        else
            error = Format("Cannot load {}. Expected FAPV v{}. Rebake older fields.", path, FProbeVolume::FormatVersion);
    }

    void Workspace::FitProbeGrid()
    {
        auto& region = SelectedProbe();
        if (!scene->SetProbeWorldGrid(region, FitProbeBounds(*scene, scene->ProbeWorldGrid(region))))
            error = "Give the probe volume and its parents nonzero scale.";
    }

    bool Workspace::CanBakeProbes()
    {
        if (!scene)
            return false;
        if (game || still || playing || !loads.empty() || lightmapJob || probeBake.Active() ||
            (environmentFailed && scene->environmentMap && scene->useEnvironmentMap) ||
            requestProbeBake || pendingProbes || clearProbes || !device->GetCapabilities().raytracingInline ||
            scene->instanceNodes.empty())
            return false;
        // The toolbar checks this each frame. Resolve placement only in the
        // open settings panel and when a bake is actually requested.
        return true;
    }

    void Workspace::RequestProbeBake()
    {
        if (!CanBakeProbes() || !CheckBakeMipBudget("Probe bake"))
            return;
        if (SelectedProbe().grid.lower == float3(0) && SelectedProbe().grid.upper == float3(0))
            FitProbeGrid();
        bakingLayout = scene->ProbeLayout(&draftProbe);
        auto base = ProbeBaseLayout(ProbeSettings(scene->probes, bakingLayout)).probes;
        if (!base)
        {
            error = "Check visible bounds and spacing. The base field must fit in a 1 GiB FAPV file.";
            showProbes = true;
            return;
        }
        if (scene->probeRegions.empty())
        {
            RecordProbeEdit("Add scene probe volume");
            FinishEdit();
        }
        bakingProbes = scene->probes;
        requestProbeBake = true;
        completedTask = nullptr;
        jobTimer.Start();
    }

    void Workspace::DrawProbeToolbar(int index, bool compact)
    {
        const float side = ImGui::GetFrameHeight();
        auto* draw = ImGui::GetWindowDrawList();
        auto divider = ImGui::GetCursorScreenPos();
        divider.x -= ImGui::GetStyle().ItemSpacing.x * .5f;
        draw->AddLine({divider.x, divider.y + UI::Pixels(2)}, {divider.x, divider.y + side - UI::Pixels(2)},
                      ImGui::GetColorU32(ImGuiCol_Separator));
        if (compact)
        {
            if (ImGui::Button(PSI_BOLT "##APV", {side, side}))
                ImGui::OpenPopup("APV");
            ImGui::SetItemTooltip("Diffuse probe gizmos");
            if (!ImGui::BeginPopup("APV"))
                return;
        }
        const char* labels[] = {"Bake bounds", "Probe spheres", "Brick grid", "Occupancy"};
        bool* flags[] = {&showProbeBounds, &showProbeSpheres, &showProbeBricks, &showProbeOccupancy};
        for (int i = 0; i < std::size(flags); ++i)
        {
            auto& enabled = *flags[i];
            if (compact)
            {
                if (ImGui::MenuItem(labels[i], nullptr, &enabled))
                    Focus(index);
                continue;
            }
            if (i)
                ImGui::SameLine(0, UI::Pixels(1));
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(enabled ? ImGuiCol_HeaderActive : ImGuiCol_FrameBg));
            ImGui::PushID(labels[i]);
            if (ImGui::Button("##toggle", {side, side}))
            {
                enabled = !enabled;
                Focus(index);
            }
            ImGui::PopID();
            ImGui::PopStyleColor();
            ImGui::SetItemTooltip("APV  /  %s%s", labels[i], i && !scene->probes.field ? " (requires a bake)" : "");
            auto p = ImGui::GetItemRectMin();
            auto at = [&](float x, float y) { return ImVec2(p.x + side * x, p.y + side * y); };
            auto ink = ImGui::GetColorU32(enabled ? ImGuiCol_Text : ImGuiCol_TextDisabled);
            auto line = [&](float x, float y, float u, float v)
            { draw->AddLine(at(x, y), at(u, v), ink, UI::Pixels(1.2f)); };
            if (i == 0)
            {
                draw->AddQuad(at(.5f,.15f), at(.81f,.32f), at(.5f,.49f), at(.19f,.32f), ink, UI::Pixels(1.2f));
                for (float x : {.19f, .81f})
                {
                    line(x,.32f,x,.65f);
                    line(x,.65f,.5f,.83f);
                }
                line(.5f,.49f,.5f,.83f);
            }
            else if (i == 1)
            {
                for (auto c : {at(.5f,.3f), at(.31f,.64f), at(.69f,.64f)})
                    draw->AddCircleFilled(c, .145f * side, ink, 16);
            }
            else if (i == 2)
            {
                draw->AddRect(at(.18f,.18f), at(.82f,.82f), ink, 0, 0, UI::Pixels(1.2f));
                line(.5f,.18f,.5f,.82f);
                line(.18f,.5f,.82f,.5f);
                line(.5f,.34f,.82f,.34f);
                line(.66f,.18f,.66f,.5f);
            }
            else
            {
                draw->AddQuadFilled(at(.5f,.12f), at(.81f,.29f), at(.5f,.46f), at(.19f,.29f), ink);
                draw->AddQuadFilled(at(.17f,.36f), at(.46f,.52f), at(.46f,.84f), at(.17f,.68f), ink);
                draw->AddQuadFilled(at(.83f,.36f), at(.54f,.52f), at(.54f,.84f), at(.83f,.68f), ink);
            }
            if (enabled)
                draw->AddLine(at(.03f,.97f), at(.97f,.97f), ImGui::GetColorU32(ImGuiCol_TabSelectedOverline), UI::Pixels(2));
        }
        if (compact)
            ImGui::EndPopup();
    }

    SharedPtr<const FProbeDebug> Workspace::FindProbeDebug(const SharedPtr<const FProbeVolume>& field) const
    {
        for (auto& [volume, debug] : probeDiagnostics)
            if (field == volume)
                return debug;
        return {};
    }

    void Workspace::DrawProbeStatus(int index)
    {
        auto& view = views.at(index);
        int mode = view.display == Display::Rendered ? int(view.config.probeDebug) : 0;
        bool unavailable = scene->gpu->ProbeSunUnavailable();
        bool projected = scene->gpu->ProbeSunOutOfRange();
        const char* note = unavailable ? "Check Sun source and rebake the sun arc" : "Sun bounce projected onto baked arc";
        auto status = Format("{} probes    {} bricks", publishedProbes->probes.size(), publishedProbes->bricks.size());
        auto* ev = ProbeViewExposure(view);
        auto label = Format("APV  {}{}  " PSI_CHEVRON_DOWN "###ProbeView",
                            view.display == Display::Rendered ? probeViewNames[mode] : "View",
                            ev && *ev != 0 ? Format("  {:+.2f} EV", *ev) : String{});
        float right = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - UI::Pixels(4);
        float free = right - ImGui::GetItemRectMax().x - ImGui::GetStyle().ItemSpacing.x;
        float button = ImGui::CalcTextSize(label.c_str(), nullptr, true).x + 2 * ImGui::GetStyle().FramePadding.x;
        if (free < button)
        {
            label = "APV###ProbeView";
            button = ImGui::CalcTextSize("APV").x + 2 * ImGui::GetStyle().FramePadding.x;
            if (free < button)
                return;
        }
        const char* text = unavailable ? PSI_WARNING_SIGN " Sun bounce unavailable" :
                           projected ? PSI_SUN " Sun bounce projected" : status.c_str();
        float w = ImGui::CalcTextSize(text).x + UI::Pixels(12);
        if (free >= button + w)
        {
            ImGui::SameLine();
            ImGui::SetCursorScreenPos({right - button - w, ImGui::GetCursorScreenPos().y});
            ImGui::TextColored(unavailable ? ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram)
                                     : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), "%s", text);
            if (unavailable || projected)
                ImGui::SetItemTooltip("%s", note);
        }
        ImGui::SameLine();
        ImGui::SetCursorScreenPos({right - button, ImGui::GetCursorScreenPos().y});
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {ImGui::GetStyle().FramePadding.x, 0});
        if (ImGui::Button(label.c_str()))
        {
            Focus(index);
            ImGui::OpenPopup("Probe views");
        }
        ImGui::PopStyleVar();
        ImGui::SetItemTooltip("Diffuse probe view for this camera");
        if (ImGui::BeginPopup("Probe views"))
        {
            ImGui::TextDisabled("%s", status.c_str());
            if (unavailable || projected)
                ImGui::TextUnformatted(note);
            ImGui::Separator();
            bool hasSky = !publishedProbes->transfer.empty();
            ImGui::BeginDisabled(!hasSky);
            if (ImGui::MenuItem("Specular sky occlusion", nullptr, &view.config.probeSpecularOcclusion))
                view.rebuild = true;
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s",
                                  hasSky ? "Use baked sky visibility for environment reflections in Lit."
                                         : "Enable Precompute Radiance Transfer and rebake to store sky visibility.");
            ImGui::EndDisabled();
            bool hasFaces = publishedProbes && !publishedProbes->sharedFaces.empty();
            ImGui::BeginDisabled(!hasFaces || (device->GetCapabilities().raytracingInline && view.config.probeExactVisibility));
            if (ImGui::MenuItem("Shared face visibility", nullptr, &view.config.probeSharedVisibility))
                view.rebuild = true;
            ImGui::EndDisabled();
            ImGui::Separator();
            auto debug = FindProbeDebug(publishedProbes);
            bool spheres = showProbeSpheres && (!probeColor || ProbeMetricUnavailable(probeColor, debug.get()));
            if (ev || spheres)
            {
                ImGui::PushItemWidth(UI::Pixels(155));
                DrawProbeExposure(view);
                if (spheres)
                    SphereExposure(probeSphereEV);
                ImGui::PopItemWidth();
                ImGui::Separator();
            }
            const int order[] = {0, 5, 4, 6, 1, 2, 3, ProbeSamples, ProbeCacheReuse, ProbeGatherUncertainty,
                                 ProbeCacheUncertainty, ProbePilotRSE, ProbeSurfaceSamples, ProbeSurfaceUncertainty, ProbeSurfaceHits};
            for (int k : order)
            {
                if (k == 7)
                    ImGui::SeparatorText("Scene bake");
                const char* reason = nullptr;
                if (k >= 7)
                {
                    reason = ProbeMetricUnavailable(k, debug.get());
                }
                ImGui::BeginDisabled(reason != nullptr);
                if (ImGui::MenuItem(probeViewNames[k], nullptr, view.display == Display::Rendered && k == mode))
                {
                    view.SetDisplay(Display::Rendered);
                    view.config.probeDebug = uint32_t(k);
                    view.rebuild = true;
                    selectedPass = -1;
                }
                ImGui::EndDisabled();
                if (reason && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("%s", reason);
                if (!reason && k >= 7)
                {
                    const char* help[] = {
                        "Gathered paths as a fraction of the path budget. Training paths are separate.",
                        "Fraction of gathered paths that reused a cached continuation.",
                        "Estimated relative standard error of the mean transfer over 64-path blocks. Ignores training "
                        "noise.",
                        "Average cell RSE over measured gather hits. A dim cell counts once per hit. "
                        "Training tests each cell's weighted contribution to the probe instead.",
                        "Training paths per surface cell. Log scale. Gray marks an unmatched surface.",
                        "Estimated relative standard error of the cell's transfer. Gray marks missing or zero-energy "
                        "data.",
                        "Gather paths that reused each cell. Log scale. Gray marks an unmatched surface.",
                        "Per-probe training RSE with the bake's absolute tolerance applied. "
                        "The center of the scale is the training target."};
                    ImGui::SetItemTooltip("%s", help[k - 7]);
                }
                if (k == 6)
                    ImGui::SetItemTooltip(
                        "White is open sky or no PRT coverage. Black is blocked. Ignores the Lit toggle.");
                if (k == 5)
                    ImGui::SetItemTooltip("Baked diffuse lighting with material color. No direct lights or realtime effects.");
                if (k == 4)
                    ImGui::SetItemTooltip("Probe lighting before material color.");
            }
            ImGui::EndPopup();
        }
    }

    void Workspace::DrawProbes()
    {
        ImGui::SetNextWindowSize({UI::Pixels(408), 0}, ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("Diffuse probes", &showProbes))
        {
            ImGui::End();
            return;
        }
        if (!scene->probeIssue.empty())
            ImGui::TextWrapped("%s", scene->probeIssue.c_str());
        auto& regions = scene->probeRegions;
        bool busy = probeBake.Active() || requestProbeBake;
        ImGui::BeginDisabled(busy || still || !loads.empty() || pendingProbes || clearProbes);
        ImGui::TextWrapped("All visible volumes share one scene grid. Overlaps use the finer subdivision at bake time.");
        if (ImGui::BeginCombo("Volume", scene->ProbeName(SelectedProbe()).c_str()))
        {
            for (size_t i = 0; i < regions.size(); ++i)
            {
                ImGui::PushID(int(i));
                auto& r = regions[i];
                if (ImGui::Selectable(Format("{}{}", scene->ProbeName(r), scene->ProbeVisible(r) ? "" : " (hidden)").c_str(),
                                      selectedProbe == i))
                {
                    FinishEdit();
                    selectedProbe = i;
                    if (r.node >= 0)
                        SelectNode(r.node);
                    showProbeBounds = true;
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        if (regions.empty() && draftProbe.grid.upper == draftProbe.grid.lower)
            FitProbeGrid();
        if (ImGui::Button("Add volume"))
        {
            FinishEdit();
            auto& parent = SelectedProbe();
            ProbeRegion local = parent;
            local.grid = scene->ProbeWorldGrid(parent);
            if (!regions.empty())
            {
                local.name = Format("Volume {}", regions.size() + 1);
                local.minLevel = 1;
                local.maxLevel = 2;
                auto extent = local.grid.upper - local.grid.lower;
                local.grid.lower += extent * .25f;
                local.grid.upper -= extent * .25f;
            }
            else
                draftProbe = {};
            local.grid.counts = uint3(4);
            selectedProbe = regions.size();
            scene->CreateProbeOwner(local);
            regions.push_back(std::move(local));
            SelectNode(regions.back().node);
            showProbeBounds = true;
            Edited("Add probe volume", allFields);
            FinishEdit();
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(regions.empty());
        if (ImGui::Button("Remove"))
            RemoveProbeVolume(selectedProbe);
        ImGui::SetItemTooltip("Detach the component and keep its owner node.");
        ImGui::EndDisabled();
        auto& region = SelectedProbe();
        auto& s = scene->probes;
        auto& activeProbes = s.field;
        const bool bakedPRT = activeProbes && !activeProbes->transfer.empty();
        if (region.grid.upper == float3(0) && region.grid.lower == float3(0))
            FitProbeGrid();
        auto grid = scene->ProbeWorldGrid(region);
        auto previousGrid = grid;
        auto before = s;
        auto previousRegion = region;
        if (region.node >= 0)
        {
            if (ImGui::Button("Select owner"))
                SelectNode(region.node);
            ImGui::SameLine();
            ImGui::TextDisabled("%s", scene->ProbeName(region).c_str());
        }
        else
            ImGui::InputText("Name", &region.name);
        DrawSubdivision(region, s.spacing);
        ImGui::EndDisabled();
        if (activeProbes)
        {
            ImGui::Text("Current bake    %s, %s%s%s", ProbeBakeMode(*activeProbes),
                        (activeProbes->bakeOptions & FProbeVolume::LightBVH) ? "Light BVH" : "Uniform",
                        (activeProbes->bakeOptions & FProbeVolume::SurfaceCache) ? " + surface cache" : "",
                        activeProbes->cellVisibility.empty() ? "" : ", octant visibility");
            ImGui::Text("%zu probes, %zu bricks, %.2f MiB", activeProbes->probes.size(), activeProbes->bricks.size(),
                        double(activeProbes->StorageBytes()) / 1048576.);
            size_t parents = activeProbes->children.empty() ? activeProbes->bricks.size() :
                activeProbes->children.size() / 27;
            ImGui::TextDisabled("%u base tiles    %zu at 3x    %zu at 9x", activeProbes->CoarseTileCount(), parents,
                                activeProbes->bricks.size() - parents);
            if (!activeProbes->sharedFaces.empty())
                ImGui::TextDisabled("Shared face visibility    %.1f KiB", activeProbes->sharedFaces.size() / 256.);
            if (auto debug = FindProbeDebug(activeProbes); debug && debug->leafCells)
            {
                ImGui::TextDisabled("Visibility varies in %u / %u leaf cells (%.1f%%), %u uncovered",
                                    debug->disagreeingCells, debug->leafCells,
                                    100.f * debug->disagreeingCells / debug->leafCells, debug->uncoveredCells);
                ImGui::SetItemTooltip("Eight subcell centers tested against the eight corner probes at bake time.");
                if (debug->disputedQuadrants)
                    ImGui::TextDisabled("Shared faces    %u disputed quadrants, %u blocked, %u corner rays",
                                        debug->disputedQuadrants, debug->blockedQuadrants, debug->faceCornerRays);
                if (debug->surfaceCells)
                    ImGui::TextDisabled("Surface visibility    %u planes retained in %u cells tested",
                                        debug->surfacePlanes, debug->surfaceCells);
            }
            if (auto debug = FindProbeDebug(activeProbes); debug && (debug->trainingPaths || debug->targetCacheRSE > 0 || debug->targetGatherRSE > 0))
            {
                ImGui::TextDisabled("%llu paths traced (%llu training)", (unsigned long long)debug->tracedPaths,
                                    (unsigned long long)debug->trainingPaths);
                if (debug->targetGatherRSE > 0)
                    ImGui::TextDisabled("Gather RSE %.2f%%    %u / %u probes met target, %u at path limit",
                                        100 * debug->targetGatherRSE, debug->gatherConverged, debug->gatherTotal, debug->gatherLimited);
                if (debug->targetCacheRSE > 0)
                    ImGui::TextDisabled("%s (target %.1f%%)", debug->TrainingStatus(), 100 * debug->targetCacheRSE);
                auto& c = debug->convergence;
                if (c.requiredPercent)
                {
                    ImGui::TextDisabled("%u / %u probes converged (%u%% required)", c.converged, c.total, c.requiredPercent);
                    if (c.percentileRSE >= 0)
                        ImGui::TextDisabled("P%u probe RSE    %.2f%%", c.requiredPercent, 100 * c.percentileRSE);
                    ImGui::SetItemTooltip("Pilot estimates for probes with cache hits. Hover a probe sphere for its RSE.");
                }
                if (debug->cacheRSE >= 0)
                {
                    ImGui::TextDisabled("Mean cache RSE    %.1f%%", 100 * debug->cacheRSE);
                    ImGui::SetItemTooltip("Relative standard error of measured cells, weighted by initial hits.\n"
                                          "Excludes spatial bias and cells with no measured energy.");
                }
            }
            if (scene->gpu->ProbeSunUnavailable())
                ImGui::TextWrapped("Check Sun source and rebake the sun arc.");
            else if (scene->gpu->ProbeSunOutOfRange())
                ImGui::TextWrapped("Sun bounce uses the nearest point on the baked arc. Drag the mint handle to align the light.");
            auto& view = views.at(focused);
            if (publishedProbes)
                DrawProbeExposure(view);
            if (bakedPRT)
            {
                if (ImGui::Checkbox("Specular sky occlusion", &view.config.probeSpecularOcclusion))
                    view.rebuild = true;
                ImGui::SetItemTooltip("Applies the scene field to this viewport.");
            }
            else
                ImGui::TextDisabled("Static probes have no specular sky occlusion.");
            const bool exact = device->GetCapabilities().raytracingInline && view.config.probeExactVisibility;
            const bool hasFaces = publishedProbes && !publishedProbes->sharedFaces.empty();
            ImGui::BeginDisabled(!hasFaces || exact);
            if (ImGui::Checkbox("Shared face visibility", &view.config.probeSharedVisibility))
                view.rebuild = true;
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Blend disputed corners and recover missed probes on matching surfaces.\n"
                                  "Rebake adaptive probes to add surface masks. Exact RT bypasses both corrections.");
            ImGui::EndDisabled();
            ImGui::BeginDisabled(exact || view.config.probeDebug != 0);
            if (ImGui::SliderFloat("APV noise radius", &view.ubo.probeNoiseRadius, 0.f, .05f, "%.3f m", ImGuiSliderFlags_AlwaysClamp))
                view.ubo.accumulatedFrames = 0;
            ImGui::SetItemTooltip("Jitter opaque Lit lookups along the surface. Zero disables noise. TAA or FSR averages samples.");
            ImGui::EndDisabled();
            if (device->GetCapabilities().raytracingInline)
            {
                if (ImGui::Checkbox("Exact visibility (RT)", &view.config.probeExactVisibility))
                    view.rebuild = true;
                ImGui::SetItemTooltip("Trace from the biased surface to each valid probe's final bake position. "
                                      "All live mesh triangles block these rays.");
            }
        }
        else
            ImGui::TextUnformatted("No baked probes");
        ImGui::SeparatorText("Viewport gizmos");
        ImGui::Checkbox("Bake bounds", &showProbeBounds);
        ImGui::SetItemTooltip("Drag a face in a perspective or orthographic view. Escape cancels the drag.");
        ImGui::SameLine();
        ImGui::Checkbox("Probe spheres", &showProbeSpheres);
        ImGui::SameLine();
        ImGui::Checkbox("Brick grid", &showProbeBricks);
        ImGui::Checkbox("Occupancy", &showProbeOccupancy);
        ImGui::SetItemTooltip("Show allocated blocks from the current bake, including partially filled base tiles.");
        if (activeProbes && !scene->ProbeGridMatches())
            ImGui::TextWrapped("Placement changed. Lighting and gizmos still use the last scene bake.");
        if (showProbeSpheres || showProbeBricks || showProbeOccupancy)
        {
            if (showProbeOccupancy)
            {
                UI::ModeButtons("Blocks", probeBlockLevel, {"Base tiles", "3x", "9x", "3x + 9x"});
                ImGui::SliderFloat("Opacity", &probeBlockOpacity, 0.f, 1.f, "%.2f");
                ImGui::SetItemTooltip("Opacity per block. In the combined view, 3x blocks use 40%% of this value.");
                if (!probeBlockLevel)
                    ImGui::TextWrapped("Blue to cyan shows 1 to 27 occupied cells per base tile. Empty tiles are hidden.");
                else
                    ImGui::TextWrapped("Orange shows 3x bricks and green shows 9x bricks. One block per allocated brick.");
            }
            ImGui::DragFloat("Draw distance", &probeDistance, .25f, .1f, 10000.f, "%.1f m", ImGuiSliderFlags_AlwaysClamp);
            if (showProbeSpheres)
            {
                ImGui::SliderFloat("Sphere radius", &probeRadius, 2.f, 16.f, "%.1f px");
                auto debug = FindProbeDebug(activeProbes);
                ImGui::BeginDisabled(!debug);
                int selected = ProbeMetricUnavailable(probeColor, debug.get()) ? 0 : probeColor;
                if (ImGui::BeginCombo("Sphere color", selected ? probeViewNames[selected] : "Irradiance"))
                {
                    const int colors[] = {0, ProbeSamples, ProbeCacheReuse, ProbeGatherUncertainty, ProbeCacheUncertainty, ProbePilotRSE};
                    for (int mode : colors)
                    {
                        const char* reason = ProbeMetricUnavailable(mode, debug.get());
                        ImGui::BeginDisabled(reason != nullptr);
                        if (ImGui::Selectable(mode ? probeViewNames[mode] : "Irradiance", mode == selected))
                            probeColor = mode;
                        ImGui::EndDisabled();
                        if (reason && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                            ImGui::SetTooltip("%s", reason);
                    }
                    ImGui::EndCombo();
                }
                ImGui::EndDisabled();
                if (!selected)
                    SphereExposure(probeSphereEV);
                if (!debug)
                    ImGui::TextDisabled("Rebake to inspect probe statistics.");
                ImGui::TextWrapped("Red rims mark invalid probes. Gold rings and lines show relocation from the grid.");
            }
            if (showProbeBricks)
                ImGui::TextWrapped("Blue shows the base grid, orange 3x and green 9x refinement.");
        }
        ImGui::SeparatorText("Scene bake settings");
        ImGui::BeginDisabled(busy || still || !loads.empty());
        bool presetChanged = BakePresetButtons(s);
        ImGui::Checkbox("Precompute Radiance Transfer (PRT)", &s.precomputeRadianceTransfer);
        ImGui::SetItemTooltip("Stores sky visibility and diffuse transfer for changing environments. "
                              "Stores additional transfer coefficients per probe.");
        if (s.precomputeRadianceTransfer)
        {
            ImGui::TextWrapped("Enables sky relighting and specular sky occlusion.");
            ProbeSunControl(*this);
            ImGui::SliderFloat("Sun half arc", &s.sunHalfArc, 0, 90, "%.1f degrees");
            ImGui::SetItemTooltip("Zero keeps bounced sunlight fixed. A positive half arc bakes five directions "
                                  "centered on the current sun. Other lights stay fixed.");
            if (s.sunHalfArc > 0 && (!activeProbes || activeProbes->sun.empty() ||
                std::abs(degrees(activeProbes->sunHalfArc) - s.sunHalfArc) > .001f))
                ImGui::TextDisabled("Bake the scene to update the sun arc.");
        }
        else
        {
            s.sunHalfArc = 0;
            ImGui::TextWrapped("Static lighting uses the current sky and sun. No specular sky occlusion.");
        }
        if (activeProbes && s.precomputeRadianceTransfer != bakedPRT)
            ImGui::TextWrapped("Bake the scene to replace the current %s bake.", ProbeBakeMode(*activeProbes));
        ImGui::SeparatorText("Volume bounds");
        ImGui::TextWrapped("Bakes visible rigid meshes, lights and sky. Glass uses approximate coverage. "
                           "Specular and volume bounces are omitted.");
        if (ImGui::Button("Fit scene"))
            grid = FitProbeBounds(*scene, grid);
        ImGui::SameLine();
        ImGui::BeginDisabled(selection.rows.empty() || !grid.ValidAxes());
        if (ImGui::Button("Fit selection"))
        {
            auto box = VisibleMeshBounds(*scene, mat4(inverse(grid.axes)), &selection);
            if (box.IsValid())
            {
                float3 margin = std::max(.25f, s.spacing) / grid.FaceDistances();
                grid.lower = box.min - margin;
                grid.upper = box.max + margin;
                showProbeBounds = true;
            }
            else
                error = "Select at least one visible mesh or its parent.";
        }
        ImGui::SetItemTooltip(
            "Include selected meshes and descendants, plus one base cell.");
        ImGui::EndDisabled();
        ImGui::DragFloat3("Minimum", &grid.lower.x, .02f);
        ImGui::DragFloat3("Maximum", &grid.upper.x, .02f);
        if (grid != previousGrid && !scene->SetProbeWorldGrid(region, grid))
            error = "Give the probe volume and its parents nonzero scale.";
        ImGui::SeparatorText("Scene grid and sampling");
        ImGui::DragFloat("Base spacing", &s.spacing, .01f, .01f, 10000.f, "%.3f m", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("Anchor the lattice at world zero and snap the union of visible boxes outward to whole cells.");
        auto layout = scene->ProbeLayout(&draftProbe);
        auto& lattice = layout.grid;
        const auto statsHash = FNV1a64(layout.hash, s.visibility, s.precomputeRadianceTransfer, s.sunHalfArc > 0);
        if (probeStatsHash != statsHash)
        {
            probeStatsHash = statsHash;
            probeStats = ProbeBaseLayout(ProbeSettings(s, layout));
        }
        if (lattice.ValidBounds())
            ImGui::Text("%zu visible volumes    %u x %u x %u", layout.regions.size(), lattice.counts.x,
                        lattice.counts.y, lattice.counts.z);
        int samples = int(s.samples), bounces = int(s.bounces);
        if (s.precomputeRadianceTransfer)
        {
            auto showTooltip = [](int i) {
                static constexpr const char* tips[] = {
                    "Choose the first direction of every path uniformly over the sphere.",
                    "After 64 uniform paths per probe, learn which directions to favor\n"
                    "from the combined strength of all stored transfer coefficients.",
                    "After 64 uniform paths per probe, favor directions that contribute\n"
                    "the most light under two sky gradients and the baked sun positions.",
                    "Trace 64 extra rays per probe to find nearby static surfaces.\n"
                    "After 64 uniform paths, weight the Relit guide by how much those\n"
                    "surfaces use the probe. Fall back to Relit if none do."};
                ImGui::SetItemTooltip("%s", tips[i]);
            };
            int guide = int(s.guide);
            if (UI::ModeButtons("Gather guide", guide, {"Uniform", "Transport", "Relit", "Receiver"}, showTooltip))
                s.guide = ProbeGuide(guide);
        }
        if (ImGui::Checkbox("Adaptive gather", &s.adaptiveGather) && s.adaptiveGather)
            s.maxGatherSamples = std::max(s.samples, s.maxGatherSamples);
        ImGui::SetItemTooltip("Continue sampling each probe until its Gather uncertainty reaches the target or it hits the path limit.");
        if (ImGui::InputInt(s.adaptiveGather ? "Minimum gather paths per probe" : "Gather paths per probe", &samples, 64, 1024))
        {
            s.samples = std::clamp(samples, 1, 1 << 20);
            if (s.adaptiveGather)
                s.maxGatherSamples = std::max(s.samples, s.maxGatherSamples);
        }
        if (s.adaptiveGather)
        {
            float percent = 100 * s.targetGatherRSE;
            if (ImGui::SliderFloat("Target gather RSE", &percent, .1f, 100.f, "%.1f%%",
                                   ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp))
                s.targetGatherRSE = percent / 100;
            ImGui::SetItemTooltip("Checks the mean diffuse transfer every 64 paths after at least 16 blocks and the minimum path count.\n"
                                  "Probes with no measurable signal run to the path limit.");
            int limit = int(s.maxGatherSamples);
            if (ImGui::InputInt("Maximum gather paths per probe", &limit, 1024, 8192))
                s.maxGatherSamples = uint32_t(std::clamp(limit, int(s.samples), 1 << 20));
        }
        if (ImGui::SliderInt("Bounces", &bounces, 1, 8))
            s.bounces = uint32_t(bounces);
        if (layout.levels)
            s.visibility = true;
        else
            ImGui::Checkbox("Classify and relocate probes", &s.visibility);
        int lightSampler = int(s.lightSamplerMode);
        if (UI::ModeButtons("Light sampler", lightSampler, {"Light BVH", "Uniform (reference)"}))
            s.lightSamplerMode = LightSampler(lightSampler);
        ImGui::SetItemTooltip("Selects lights for the scene bake, including surface cache training.\n"
                              "Sky visibility and the relightable sun are sampled separately.");
        ImGui::Checkbox("Diffuse surface cache", &s.surfaceCache);
        ImGui::SetItemTooltip("Shares indirect bounces across the scene field.\n"
                              "Can soften lighting across nearby surfaces. The cache is discarded after baking.");
        ImGui::BeginDisabled(!s.surfaceCache || !s.bounces);
        ImGui::Checkbox("Adaptive training", &s.adaptiveTraining);
        ImGui::SetItemTooltip("Refine noisy cells after the initial pass.\n"
                              "Stores up to four surface hits per cell during baking (32 MiB extra).");
        if (s.adaptiveTraining)
        {
            int criterion = !s.stopAtCacheRSE ? 0 : s.perProbeRSE ? 2 : 1;
            if (UI::ModeButtons("Convergence criterion", criterion, {"Path budget", "Mean cache RSE", "Per-probe RSE"}))
            {
                s.stopAtCacheRSE = criterion != 0;
                s.perProbeRSE = criterion == 2;
            }
            ImGui::SetItemTooltip("RSE modes replace the training path budget with a target.\n"
                                  "Per-probe RSE maps shared cells with a 64-ray pilot per valid probe.");
        }
        bool byError = s.adaptiveTraining && s.stopAtCacheRSE;
        if (!byError)
        {
            int training = int(s.trainingSamples);
            if (ImGui::InputInt("Training paths (0 = auto)", &training, 64, 1024))
                s.trainingSamples = uint32_t(std::clamp(training, 0, 1 << 20));
            ImGui::SetItemTooltip("Extra paths per valid probe to train the shared cache before gathering.\n"
                                  "Auto uses half the gather budget, rounded up. Set to 0 to restore auto.");
        }
        auto paths = s.trainingSamples ? s.trainingSamples : ProbeBakeSettings::AutoTrainingSamples(s.samples);
        if (!byError && s.surfaceCache && s.bounces && !s.trainingSamples)
            ImGui::TextDisabled("Auto budgets %u paths per valid probe.", paths);
        if (s.adaptiveTraining)
        {
            int initial = int(s.initialTrainingSamples), cap = int(s.maxCellSamples);
            if (ImGui::InputInt("Initial paths per probe", &initial, 64, 1024))
                s.initialTrainingSamples = uint32_t(std::clamp(initial, 1, 1 << 20));
            if (!byError && s.initialTrainingSamples >= paths)
                ImGui::TextWrapped("Initial paths use the entire training budget. Lower them to enable refinement.");
            float percent = 100 * s.targetCacheRSE;
            bool local = byError && s.perProbeRSE;
            if (ImGui::SliderFloat(local ? "Target probe RSE" : "Target cache RSE", &percent, 1, 100, "%.1f%%",
                                   ImGuiSliderFlags_AlwaysClamp))
                s.targetCacheRSE = percent / 100;
            ImGui::SetItemTooltip("%s", local ?
                "Relative error target for each probe's cached diffuse transfer.\n"
                "Excludes gather noise and spatial bias." : byError ?
                "Stop when the mean relative standard error of measured cells reaches this target.\n"
                "Initial hit counts weight the mean. Zero-energy cells have no estimate." :
                "Per-cell relative standard error target with an absolute error floor.\n"
                "The budget or cell limit can stop training before reaching it.");
            if (local)
            {
                float tolerance = s.absoluteTrainingTolerance;
                if (ImGui::InputFloat("Absolute training tolerance", &tolerance, 0.f, 0.f, "%.7g") && std::isfinite(tolerance))
                    s.absoluteTrainingTolerance = std::max(0.f, tolerance);
                ImGui::SetItemTooltip("A probe passes when its estimated transfer error meets either the relative or absolute target.\n"
                                      "Lower values refine darker probes. Zero uses the relative target alone.");
                int required = int(s.requiredConvergence);
                if (ImGui::SliderInt("Required convergence", &required, 1, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp))
                    s.requiredConvergence = uint32_t(required);
                ImGui::SetItemTooltip("Share of probes with mapped cache hits that must meet the target.\n"
                                      "Unmeasurable mapped probes count as unconverged. The cell limit still applies.");
            }
            if (ImGui::InputInt("Cell sample limit (0 = unlimited)", &cap, 64, 1024))
                s.maxCellSamples = uint32_t(std::clamp(cap, 0, 1 << 20));
            ImGui::SetItemTooltip("Zero allows refinement until the selected criterion is met or no cell can improve.\n"
                                  "A positive limit caps further sampling of each cell. All initial hits are kept.");
        }
        ImGui::Checkbox("Retain surface cache diagnostics", &retainProbeSurfaces);
        ImGui::SetItemTooltip(
            "Keep an 8 MiB snapshot for surface heatmaps in this session. Excluded from saved bakes.");
        ImGui::EndDisabled();
        if (!s.precomputeRadianceTransfer && !s.adaptiveGather)
            ImGui::Checkbox("Adaptive sampling", &s.adaptiveSampling);
        auto storage = ProbeSettings(s, layout).BaseStorage(probeStats.probes, probeStats.cells);
        ImGui::Text("%u covered cells    %u base tiles", probeStats.cells, probeStats.tiles);
        ImGui::Text("%u base probes, %.2f MiB before refinement", probeStats.probes, storage.PayloadBytes() / 1048576.);
        ImGui::SetItemTooltip("Base payload excludes local refinements, shared-face corrections and GPU atlas packing.");
        if (before != s || previousRegion != region)
            RecordProbeEdit(presetChanged ? "Apply probe bake preset" : "Edit probe volume");
        bool rt = device->GetCapabilities().raytracingInline;
        ImGui::BeginDisabled(!CanBakeProbes() || !probeStats.probes);
        if (ImGui::Button("Bake scene"))
            RequestProbeBake();
        ImGui::EndDisabled();
        ImGui::SameLine();
        static SDL_DialogFileFilter filter{"Foundation diffuse probes", "fapv"};
        auto* doc = reinterpret_cast<void*>(uintptr_t(documentGeneration));
        if (ImGui::Button("Load..."))
            SDL_ShowOpenFileDialog(ProbePath<false>, doc, window, &filter, 1, nullptr, false);
        ImGui::BeginDisabled(!activeProbes);
        ImGui::SameLine();
        if (ImGui::Button("Save..."))
            SDL_ShowSaveFileDialog(ProbePath<true>, doc, window, &filter, 1, "lighting.fapv");
        ImGui::SameLine();
        if (bakedPRT)
        {
            environmentPreview = true;
            ImGui::BeginDisabled(scene->useEnvironmentMap && scene->environmentMap &&
                                 (!environmentHandles.specular.IsValid() ||
                                  scene->publishedSunSettings != scene->SunSettings()));
            if (ImGui::Button("Freeze"))
            {
                FProbeVolume frozen = *activeProbes;
                if (scene->FreezeProbes(frozen))
                    pendingProbes.emplace(std::move(frozen));
                else
                    error = "Select a compatible sun source before freezing the sun transfer.";
            }
            ImGui::EndDisabled();
            ImGui::SetItemTooltip("Store the current diffuse lighting as a static bake. "
                                  "Removes PRT, including specular sky occlusion.");
            ImGui::SameLine();
        }
        if (ImGui::Button("Clear"))
            clearProbes = true;
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        if (busy)
        {
            UI::TimedProgressBar(ProbeProgress(), ImGui::GetContentRegionAvail().x, ImGui::GetFrameHeight());
            if (ImGui::Button("Cancel bake"))
            {
                requestProbeBake = false;
                CancelProbeBake();
            }
        }
        else if (!rt)
            ImGui::TextWrapped("Baking requires ray queries. You can load a saved field here.");
        else if (playing)
            ImGui::TextUnformatted("Pause playback to bake.");
        else if (!probeStats.probes)
            ImGui::TextWrapped("Check visible bounds and spacing. The base field must fit in a 1 GiB FAPV file.");
        ImGui::End();
    }

    void Workspace::PublishProbes(ProbeVolumeHandle next)
    {
        auto& field = scene->probes.field;
        auto& gpu = *scene->gpu;
        auto old = scene->probeHandle;
        scene->probeHandle = next;
        publishedProbes = field;
        std::erase_if(probeDiagnostics, [&](auto& pair) { return pair.first != field; });
        scene->Commit();
        if (old.IsValid() != next.IsValid())
            ConfigureViews(true);
        if (old.IsValid())
            gpu.Retire(old);
    }

    UI::Progress Workspace::ProbeProgress() const
    {
        UI::Progress p{.elapsed = jobTimer.Elapsed(), .fraction = probeBake.Progress(), .stage = probeBake.StageName()};
        if (auto* debug = probeBake.Diagnostics())
            p.SetProbeStats(*debug);
        return p;
    }

    void Workspace::CancelProbeBake()
    {
        probeBake.Cancel();
        probeBakeScene.reset();
    }

    bool Workspace::PrepareProbeScene()
    {
        probeBakeScene = scene->CreateBakeScene(true);
        if (!probeBakeScene)
        {
            error = "Probe baking needs a visible, static mesh with Contribute to baked GI enabled.";
            return false;
        }
        probeBakeStamp = scene->BakeStamp(true);
        return true;
    }

    void Workspace::AdvanceProbes()
    {
        if (!scene || game || still || !loads.empty() || viewCheckpoint)
        {
            CancelProbeBake();
            requestProbeBake = false;
            reflectionBakeTarget = 0;
            return;
        }
        if (probeBake.Active() && dirty)
            return; // Validate the new committed inputs before submitting or publishing.
        if (reflectionBakeTarget)
        {
            AdvanceReflectionBake();
            return;
        }
        auto& probes = scene->probes;
        if ((requestProbeBake || probeBake.Active()) &&
            (!bakingProbes || *bakingProbes != probes || bakingLayout.hash != scene->ProbeLayout().hash))
        {
            CancelProbeBake();
            requestProbeBake = false;
            error = "Probe placement or settings changed during baking. Restart the scene bake.";
        }
        if (requestProbeBake && !dirty)
        {
            requestProbeBake = false;
            if (!PrepareProbeScene())
                return;
            auto settings = ProbeSettings(probes, bakingLayout);
            settings.collectDebug = true;
            settings.retainSurfaces = retainProbeSurfaces;
            if (!probeBake.Begin(device, *pipelineCache, jobs.get(), *probeBakeScene, settings, error))
                return CancelProbeBake();
        }
        SharedPtr<FProbeDebug> debug;
        const bool baking = probeBake.Active();
        if (baking)
        {
            if (!probeBake.Advance(*probeBakeScene, error))
                return CancelProbeBake();
            if (!probeBake.Complete())
                return;
            FProbeVolume result;
            debug = ConstructShared<FProbeDebug>(GLOBAL_ALLOC);
            if (!probeBake.Finish(result, error, debug.get()))
                return CancelProbeBake();
            probeBakeScene.reset();
            completedPaths = debug->tracedPaths;
            completedProbeDebug = debug;
            result.layoutHash = bakingLayout.hash;
            pendingProbes.emplace(std::move(result));
        }
        if (!requestProbeBake)
            bakingProbes.reset();
        ProbeVolumeHandle next;
        auto upload = [&](FProbeVolume const& field)
        {
            auto result = scene->gpu->Upload(field, next);
            if (result == GPUScene::Result::Ready) return true;
            error = result == GPUScene::Result::OutOfMemory
                ? "The probe atlas exceeds GPU memory, 3D texture or upload limits."
                : "Could not upload the scene probe field.";
            return false;
        };
        if (pendingProbes || clearProbes)
        {
            FinishEdit();
            if (pendingProbes)
            {
                bool imported = std::exchange(importingProbe, false);
                uint64_t key = scene->ProbeSourceHash(*pendingProbes);
                if (pendingProbes->sourceHash && pendingProbes->sourceHash != key && !scene->MatchesProbeSource(*pendingProbes))
                {
                    pendingProbes.reset();
                    error = "This probe file belongs to a different scene or lighting setup.";
                    return;
                }
                pendingProbes->sourceHash = key;
                // Validate GPU capacity before changing the document, settings or undo history.
                if (!upload(*pendingProbes))
                {
                    pendingProbes.reset();
                    if (baking) jobTimer.Pause();
                    return;
                }
                if (imported)
                {
                    if (scene->probeRegions.empty())
                    {
                        draftProbe.grid = pendingProbes->grid;
                        draftProbe.maxLevel = (pendingProbes->bakeOptions & FProbeVolume::SecondLevel) ? 2 :
                            (pendingProbes->bakeOptions & FProbeVolume::AdaptiveLayout) ? 1 : 0;
                        probes.Adopt(*pendingProbes);
                    }
                    else
                    {
                        auto spacing = probes.spacing;
                        probes.Adopt(*pendingProbes);
                        probes.spacing = spacing;
                    }
                }
                else if (probes.field && !probes.field->transfer.empty() && pendingProbes->transfer.empty())
                {
                    probes.precomputeRadianceTransfer = false;
                    probes.sunHalfArc = 0;
                }
                probes.field = ConstructShared<FProbeVolume>(GLOBAL_ALLOC, std::move(*pendingProbes));
                if (debug)
                    probeDiagnostics.emplace_back(probes.field, std::move(debug));
                pendingProbes.reset();
            }
            else
                probes.field.reset();
            scene->probeIssue.clear();
            RecordProbeEdit(clearProbes ? "Clear scene probes" : "Set scene probes");
            clearProbes = false;
            FinishEdit();
        }
        if (publishedProbes != probes.field)
        {
            // A restored document or undo can also supply a different field.
            if (!next.IsValid() && probes.field && !upload(*probes.field)) return;
            PublishProbes(next);
        }
        if (baking)
        {
            jobTimer.Pause();
            completedTask = "Bake";
        }
    }
} // namespace Editor
