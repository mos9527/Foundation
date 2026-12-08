#include "Style.hpp"
#include <Fonts/PlexSansIcon.h>
#include "Workspace.hpp"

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

        FProbeGrid FitGrid(Scene const& scene, uint3 counts)
        {
            auto box = FSerializedBounds::Empty();
            for (auto const& instance : scene.instances)
            {
                auto const& node = scene.nodes[instance.node];
                if (node.visible)
                    box += scene.meshes[instance.mesh].Bounds(node.world);
            }
            if (!box.IsValid())
                return {{-1, -1, -1}, {1, 1, 1}, counts};
            float margin = std::max(.01f, length(box.max - box.min) * .01f);
            return {box.min - margin, box.max + margin, counts};
        }
    } // namespace

    void Workspace::ProbeFile(const char* path, bool save)
    {
        if (!scene || !loads.empty() || game || probeBake.Active())
            return;
        if (save)
        {
            if (!activeProbes || !SaveProbeVolume(path, *activeProbes))
                error = Format("Could not save probes to {}", path);
            return;
        }
        FProbeVolume loaded;
        if (LoadProbeVolume(path, loaded))
            pendingProbes.emplace(std::move(loaded));
        else
            error = Format("Invalid or unreadable probe file {}", path);
    }

    void Workspace::FitProbeGrid()
    {
        probeSettings.grid = FitGrid(*scene, probeSettings.grid.counts);
    }

    bool Workspace::CanBakeProbes() const
    {
        auto& grid = probeSettings.grid;
        bool unset = grid.lower == float3(0) && grid.upper == float3(0);
        return scene && !game && !still && !playing && loads.empty() && !probeBake.Active() && !requestProbeBake &&
            !pendingProbes && !clearProbes && device->GetCapabilities().raytracingInline &&
            !scene->instanceNodes.empty() && (unset || grid.Size());
    }

    void Workspace::RequestProbeBake()
    {
        if (!CanBakeProbes())
            return;
        if (probeSettings.grid.lower == float3(0) && probeSettings.grid.upper == float3(0))
            FitProbeGrid();
        requestProbeBake = true;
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
        const char* labels[] = {"Bake bounds", "Probe spheres", "Brick grid"};
        bool* flags[] = {&showProbeBounds, &showProbeSpheres, &showProbeBricks};
        for (int i = 0; i < 3; ++i)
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
            ImGui::SetItemTooltip("APV  /  %s%s", labels[i], i && !activeProbes ? " (requires a bake)" : "");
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
            else
            {
                draw->AddRect(at(.18f,.18f), at(.82f,.82f), ink, 0, 0, UI::Pixels(1.2f));
                line(.5f,.18f,.5f,.82f);
                line(.18f,.5f,.82f,.5f);
                line(.5f,.34f,.82f,.34f);
                line(.66f,.18f,.66f,.5f);
            }
            if (enabled)
                draw->AddLine(at(.03f,.97f), at(.97f,.97f), ImGui::GetColorU32(ImGuiCol_TabSelectedOverline), UI::Pixels(2));
        }
        if (compact)
            ImGui::EndPopup();
    }

    void Workspace::DrawProbeStatus(int index)
    {
        auto& view = views.at(index);
        const char* modes[] = {"Lit", "Bricks", "Validity", "Weights", "Irradiance", "Bake Only"};
        int mode = view.display == Display::Rendered ? int(view.config.probeDebug) : 0;
        bool unavailable = scene->gpu->ProbeSunUnavailable();
        bool projected = scene->gpu->ProbeSunOutOfRange();
        const char* note = unavailable ? "Sun bounce requires one directional light" : "Sun bounce projected onto baked arc";
        auto status = Format("{} probes    {} bricks", activeProbes->probes.size(), activeProbes->bricks.size());
        auto label = Format("APV  {}  " PSI_CHEVRON_DOWN "###ProbeView",
                            view.display == Display::Rendered ? modes[mode] : "View");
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
            for (int k : {0, 5, 4, 1, 2, 3})
            {
                if (ImGui::MenuItem(modes[k], nullptr, view.display == Display::Rendered && k == mode))
                {
                    view.SetDisplay(Display::Rendered);
                    view.config.probeDebug = uint32_t(k);
                    view.rebuild = true;
                    selectedPass = -1;
                }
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
        auto& grid = probeSettings.grid;
        if (grid.upper == float3(0) && grid.lower == float3(0))
            FitProbeGrid();
        bool busy = probeBake.Active() || requestProbeBake;
        if (activeProbes)
        {
            ImGui::Text("%zu probes, %zu bricks, %.2f MiB", activeProbes->probes.size(), activeProbes->bricks.size(),
                        double(activeProbes->StorageBytes()) / 1048576.);
            if (scene->gpu->ProbeSunUnavailable())
                ImGui::TextWrapped("Sun bounce requires one directional light.");
            else if (scene->gpu->ProbeSunOutOfRange())
                ImGui::TextWrapped("Sun bounce uses the nearest point on the baked arc. Drag the mint handle to align the light.");
            auto& view = views.at(focused);
            if (device->GetCapabilities().raytracingInline &&
                ImGui::Checkbox("Exact visibility (RT)", &view.config.probeExactVisibility))
                view.rebuild = true;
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
        if (showProbeSpheres || showProbeBricks)
        {
            ImGui::DragFloat("Draw distance", &probeDistance, .25f, .1f, 10000.f, "%.1f m", ImGuiSliderFlags_AlwaysClamp);
            if (showProbeSpheres)
            {
                ImGui::SliderFloat("Sphere radius", &probeRadius, 2.f, 16.f, "%.1f px");
                ImGui::TextWrapped("Red marks invalid probes. Gold rings and lines show relocation from the grid.");
            }
            if (showProbeBricks)
                ImGui::TextWrapped("Blue shows the base grid. Orange shows 3x subdivisions.");
            if (activeProbes)
            {
                auto& baked = activeProbes->grid;
                if (baked.lower != grid.lower || baked.upper != grid.upper || baked.counts != grid.counts)
                    ImGui::TextWrapped("The grid changed. Spheres and bricks still show the last bake.");
            }
        }
        ImGui::SeparatorText("Bake settings");
        ImGui::TextWrapped("The bake captures visible rigid meshes, lights and sky. Rebuild after changes. Glass uses "
                           "approximate coverage. Specular and volume bounces are omitted.");
        ImGui::BeginDisabled(busy || still || !loads.empty());
        if (ImGui::Button("Fit scene"))
            FitProbeGrid();
        ImGui::DragFloat3("Minimum", &grid.lower.x, .02f);
        ImGui::DragFloat3("Maximum", &grid.upper.x, .02f);
        int3 counts(grid.counts);
        if (ImGui::InputInt3("Resolution", &counts.x))
            grid.counts = uint3(clamp(counts, int3(2), int3(128)));
        int samples = int(probeSettings.samples), bounces = int(probeSettings.bounces);
        if (ImGui::InputInt("Paths per probe", &samples, 64, 1024))
            probeSettings.samples = std::clamp(samples, 1, 1 << 20);
        if (ImGui::SliderInt("Bounces", &bounces, 1, 8))
            probeSettings.bounces = uint32_t(bounces);
        auto& s = probeSettings;
        ImGui::Checkbox("Adaptive bricks", &s.adaptive);
        if (s.adaptive)
        {
            int budget = int(s.maxProbes);
            if (ImGui::InputInt("Probe cap (0 = 4x)", &budget))
                s.maxProbes = uint32_t(std::clamp(budget, 0, 1 << 20));
            s.visibility = true;
        }
        else
            ImGui::Checkbox("Probe visibility", &s.visibility);
        ImGui::Checkbox("Relight sky", &s.relight);
        if (s.relight)
        {
            ImGui::SliderFloat("Sun half arc", &s.sunHalfArc, 0, 90, "%.1f degrees");
            ImGui::TextWrapped(
                "Use one directional light. Its current direction is the midpoint. Zero keeps its bounce fixed.");
        }
        else
        {
            s.sunHalfArc = 0;
            ImGui::Checkbox("Adaptive sampling", &s.adaptiveSampling);
            if (s.visibility)
                ImGui::Checkbox("Filter visible neighbors", &s.filter);
        }
        uint32_t cap = s.adaptive ? std::min(1u << 20, s.maxProbes ? s.maxProbes : grid.Size() * 4) : grid.Size();
        auto bytes = sizeof(FProbeSH) + (s.visibility ? sizeof(FProbeVisibility) : 0) +
            (s.relight ? sizeof(FProbeTransfer) : 0) + (s.sunHalfArc ? sizeof(FProbeSun) : 0);
        ImGui::Text("%u base probes, up to %.2f MiB", grid.Size(),
                    (double(cap) * bytes + (s.visibility ? grid.Size() * 4. : 0) +
                     (s.adaptive ? std::min(grid.Size(), cap / 8) * 256. : 0)) /
                        1048576.);
        bool rt = device->GetCapabilities().raytracingInline;
        ImGui::BeginDisabled(!CanBakeProbes());
        if (ImGui::Button("Bake"))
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
        if (activeProbes && !activeProbes->transfer.empty())
        {
            if (ImGui::Button("Freeze"))
            {
                FProbeVolume frozen = *activeProbes;
                if (scene->gpu->FreezeProbes(frozen))
                    pendingProbes.emplace(std::move(frozen));
                else
                    error = "Freezing sun transfer requires one directional light.";
            }
            ImGui::SameLine();
        }
        if (ImGui::Button("Clear"))
            clearProbes = true;
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        if (busy)
        {
            ImGui::ProgressBar(probeBake.Progress());
            if (ImGui::Button("Cancel bake"))
            {
                requestProbeBake = false;
                probeBake.Cancel();
            }
        }
        else if (!rt)
            ImGui::TextWrapped("Baking requires ray queries. You can load a saved field here.");
        else if (playing)
            ImGui::TextUnformatted("Pause playback to bake.");
        else if (!grid.Size())
            ImGui::TextWrapped("Use increasing bounds and at most 1,048,576 probes.");
        ImGui::End();
    }

    void Workspace::AdvanceProbes()
    {
        if (!scene || game || still || !loads.empty() || viewCheckpoint)
        {
            probeBake.Cancel();
            requestProbeBake = false;
            return;
        }
        auto& gpu = *scene->gpu;
        if (requestProbeBake && !dirty)
        {
            requestProbeBake = false;
            auto mask = scene->ProbeContributors();
            auto settings = probeSettings;
            settings.contributors = mask;
            if (!probeBake.Begin(device, *pipelineCache, jobs.get(), gpu, settings, error))
                return;
        }
        if (probeBake.Active())
        {
            if (!probeBake.Advance(gpu, error) || !probeBake.Complete())
                return;
            FProbeVolume result;
            if (!probeBake.Finish(result, error))
                return;
            pendingProbes.emplace(std::move(result));
        }
        bool edit = pendingProbes.has_value() || clearProbes;
        if (!edit && activeProbes == scene->bakedProbes)
            return;
        auto target = scene->bakedProbes;
        if (clearProbes)
            target.reset();
        if (pendingProbes)
        {
            uint64_t key = scene->ProbeSourceHash(*pendingProbes);
            if (pendingProbes->sourceHash && pendingProbes->sourceHash != key)
            {
                pendingProbes.reset();
                error = "This probe file belongs to a different scene or lighting setup.";
                return;
            }
            pendingProbes->sourceHash = key;
            target = std::make_shared<FProbeVolume>(std::move(*pendingProbes));
            pendingProbes.reset();
        }
        ProbeVolumeHandle next;
        if (target)
        {
            if (gpu.Upload(*target, next) != GPUScene::Result::Ready)
            {
                error = "Could not upload diffuse probes.";
                return;
            }
            auto& s = probeSettings;
            s.grid = target->grid;
            if (target->paths)
                s.samples = target->paths;
            s.bounces = target->bounces;
            s.adaptive = (target->bakeOptions & 1) != 0;
            s.adaptiveSampling = (target->bakeOptions & 2) != 0;
            s.filter = (target->bakeOptions & 4) != 0;
            s.maxProbes = target->bakeOptions >> 8;
            s.visibility = !target->visibility.empty();
            s.relight = !target->transfer.empty();
            s.sunHalfArc = degrees(target->sunHalfArc);
        }
        if (edit)
        {
            FinishEdit();
            scene->bakedProbes = target;
            scene->probeIssue.clear();
            history.Commit(*scene, target ? "Set diffuse probes" : "Clear diffuse probes", Fields(Section::Settings));
        }
        auto old = scene->probeVolume;
        scene->probeVolume = next;
        activeProbes = std::move(target);
        clearProbes = false;
        scene->Commit();
        ConfigureViews(true);
        gpu.Retire(old);
    }
} // namespace Editor
