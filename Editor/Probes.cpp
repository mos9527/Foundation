#include "Style.hpp"
#include <misc/cpp/imgui_stdlib.h>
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

        const char* ProbeBakeMode(FProbeVolume const& field)
        {
            if (field.transfer.empty())
                return "Static";
            return field.sun.empty() ? "PRT sky" : "PRT sky and sun";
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

    void Workspace::AddProbeVolume(int owner)
    {
        if (game || !scene || scene->probeRegions.size() >= 64 || probeBake.Active() || requestProbeBake)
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
        local.spacing = .5f;
        local.minimumSpacing = local.spacing / 9;
        if (!regions.empty())
            local.priority = std::min(SelectedProbe().priority, 9999) + 1;
        local.UpdateGrid();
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
            draftProbe = {};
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
        ImGui::TextDisabled("World-aligned   %.2f x %.2f x %.2f m", grid.upper.x - grid.lower.x,
                            grid.upper.y - grid.lower.y, grid.upper.z - grid.lower.z);
        if (!scene->ProbeVisible(region))
            ImGui::TextDisabled("Hidden");
        else if (!region.field)
            ImGui::TextDisabled("No bake");
        else if (!scene->ProbeGridMatches(region))
            ImGui::TextWrapped("Placement changed. Rebake to update the lighting.");
        else
            ImGui::Text("%s    %zu probes, %zu bricks", ProbeBakeMode(*region.field), region.field->probes.size(),
                        region.field->bricks.size());

        ImGui::BeginDisabled(game || still || probeBake.Active() || requestProbeBake || !loads.empty());
        auto before = region;
        float3 size = region.grid.upper - region.grid.lower;
        float3 offset = .5f * (region.grid.lower + region.grid.upper) - scene->nodes[node].origin;
        UI::Property("Local size");
        bool resize = ImGui::DragFloat3("##size", &size.x, .02f, .001f, 100000.f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
        UI::Property("Offset");
        if (ImGui::DragFloat3("##offset", &offset.x, .02f, 0, 0, "%.3f") || resize)
        {
            auto center = scene->nodes[node].origin + offset;
            region.grid.lower = center - .5f * size;
            region.grid.upper = center + .5f * size;
        }
        if (region.spacing > 0)
        {
            UI::Property("Spacing");
            ImGui::DragFloat("##spacing", &region.spacing, .01f, .01f, 10000.f, "%.3f m", ImGuiSliderFlags_AlwaysClamp);
        }
        UI::Property("Priority");
        ImGui::DragInt("##priority", &region.priority, 1, -10000, 10000, "%d", ImGuiSliderFlags_AlwaysClamp);
        UI::Property("Edge blend");
        ImGui::DragFloat("##blend", &region.blend, .02f, 0, 10000.f, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
        if (region != before)
        {
            region.UpdateGrid();
            RecordProbeEdit("Edit Probe Volume");
        }
        selectedProbe = size_t(index);
        ImGui::BeginDisabled(!CanBakeProbes());
        if (ImGui::Button("Bake"))
            RequestProbeBake();
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Bake settings"))
        {
            showProbes = true;
            ImGui::SetWindowCollapsed("Diffuse probes", false);
            ImGui::SetWindowFocus("Diffuse probes");
        }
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
            auto& activeProbes = SelectedProbe().field;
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
            error = Format("Invalid or unreadable probe file {}", path);
    }

    void Workspace::FitProbeGrid()
    {
        auto& region = SelectedProbe();
        if (!scene->SetProbeWorldGrid(region, FitGrid(*scene, region.grid.counts)))
            error = "Give the probe volume and its parents nonzero scale.";
    }

    bool Workspace::CanBakeProbes()
    {
        if (!scene)
            return false;
        auto& region = SelectedProbe();
        auto grid = scene->ProbeWorldGrid(region);
        bool unset = grid.lower == float3(0) && grid.upper == float3(0);
        return scene->ProbeVisible(region) && !game && !still && !playing && loads.empty() && !probeBake.Active() &&
            !requestProbeBake && !pendingProbes && !clearProbes && device->GetCapabilities().raytracingInline &&
            !scene->instanceNodes.empty() &&
            (unset || (grid.Size() && (!region.Depth() || !region.maxProbes || region.maxProbes >= grid.Size())));
    }

    void Workspace::RequestProbeBake()
    {
        if (!CanBakeProbes())
            return;
        if (SelectedProbe().grid.lower == float3(0) && SelectedProbe().grid.upper == float3(0))
            FitProbeGrid();
        if (!CanBakeProbes())
        {
            showProbes = true;
            return;
        }
        bakingRegion = SelectedProbe();
        bakingGrid = scene->ProbeWorldGrid(*bakingRegion);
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
            ImGui::SetItemTooltip("APV  /  %s%s", labels[i], i && !SelectedProbe().field ? " (requires a bake)" : "");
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
        const char* modes[] = {
            "Lit", "Bricks", "Validity", "Weights", "Irradiance", "Bake Only", "Specular Sky Visibility"};
        int mode = view.display == Display::Rendered ? int(view.config.probeDebug) : 0;
        bool unavailable = scene->gpu->ProbeSunUnavailable();
        bool projected = scene->gpu->ProbeSunOutOfRange();
        const char* note = unavailable ? "Sun bounce requires one directional light" : "Sun bounce projected onto baked arc";
        size_t probes = 0, bricks = 0;
        for (auto& p : publishedProbes)
        {
            probes += p.field->probes.size();
            bricks += p.field->bricks.size();
        }
        auto status = publishedProbes.size() == 1
            ? Format("{} probes    {} bricks", probes, bricks)
            : Format("{} volumes    {} probes    {} bricks", publishedProbes.size(), probes, bricks);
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
            bool hasSky = std::ranges::any_of(publishedProbes, [](auto& p) { return !p.field->transfer.empty(); });
            ImGui::BeginDisabled(!hasSky);
            if (ImGui::MenuItem("Specular sky occlusion", nullptr, &view.config.probeSpecularOcclusion))
                view.rebuild = true;
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s",
                                  hasSky ? "Use baked sky visibility for environment reflections in Lit."
                                         : "Enable Precompute Radiance Transfer and rebake to store sky visibility.");
            ImGui::EndDisabled();
            ImGui::Separator();
            for (int k : {0, 5, 4, 6, 1, 2, 3})
            {
                if (ImGui::MenuItem(modes[k], nullptr, view.display == Display::Rendered && k == mode))
                {
                    view.SetDisplay(Display::Rendered);
                    view.config.probeDebug = uint32_t(k);
                    view.rebuild = true;
                    selectedPass = -1;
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
        if (ImGui::BeginCombo("Volume", scene->ProbeName(SelectedProbe()).c_str()))
        {
            for (size_t i = 0; i < regions.size(); ++i)
            {
                ImGui::PushID(int(i));
                auto& r = regions[i];
                if (ImGui::Selectable(Format("{}   ({})", scene->ProbeName(r), r.field ? "baked" : "unbaked").c_str(),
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
        ImGui::BeginDisabled(regions.size() >= 64);
        if (ImGui::Button("Add volume"))
        {
            FinishEdit();
            if (regions.empty())
            {
                scene->CreateProbeOwner(draftProbe);
                regions.push_back(draftProbe);
                draftProbe = {};
            }
            auto& parent = SelectedProbe();
            ProbeRegion local = parent;
            local.grid = scene->ProbeWorldGrid(parent);
            local.field.reset();
            local.precomputeRadianceTransfer = true;
            local.surfaceCache = true;
            local.lightSamplerMode = LightSampler::BVH;
            local.name = Format("Volume {}", regions.size() + 1);
            local.priority = std::min(parent.priority, 9999) + 1;
            auto extent = local.grid.upper - local.grid.lower;
            local.grid.lower += extent * .25f;
            local.grid.upper -= extent * .25f;
            local.spacing = parent.spacing > 0 ? std::max(.01f, parent.spacing * .5f) : 1.f;
            local.minimumSpacing = local.spacing / 9.f;
            local.UpdateGrid();
            selectedProbe = regions.size();
            scene->CreateProbeOwner(local);
            regions.push_back(std::move(local));
            SelectNode(regions.back().node);
            showProbeBounds = true;
            Edited("Add probe volume", allFields);
            FinishEdit();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(regions.empty());
        if (ImGui::Button("Remove"))
            RemoveProbeVolume(selectedProbe);
        ImGui::SetItemTooltip("Detach the component and keep its owner node.");
        ImGui::EndDisabled();
        auto& s = SelectedProbe();
        auto& activeProbes = s.field;
        const bool bakedPRT = activeProbes && !activeProbes->transfer.empty();
        if (s.grid.upper == float3(0) && s.grid.lower == float3(0))
            FitProbeGrid();
        auto grid = scene->ProbeWorldGrid(s);
        auto previousGrid = grid;
        auto before = s;
        if (s.node >= 0)
        {
            if (ImGui::Button("Select owner"))
                SelectNode(s.node);
            ImGui::SameLine();
            ImGui::TextDisabled("%s", scene->ProbeName(s).c_str());
        }
        else
        {
            std::string name(s.name.c_str());
            if (ImGui::InputText("Name", &name))
                s.name = name.c_str();
        }
        ImGui::DragInt("Priority", &s.priority, 1, -10000, 10000, "%d", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("Higher priority wins. At equal priority the later volume wins.");
        ImGui::DragFloat("Edge blend", &s.blend, .02f, 0, 10000, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("Fade inward from the boundary wherever another baked volume overlaps.");
        ImGui::EndDisabled();
        if (activeProbes)
        {
            ImGui::Text("Current bake    %s, %s%s", ProbeBakeMode(*activeProbes),
                        (activeProbes->bakeOptions & 32u) ? "Light BVH" : "Uniform",
                        (activeProbes->bakeOptions & 16u) ? " + surface cache" : "");
            ImGui::Text("%zu probes, %zu bricks, %.2f MiB", activeProbes->probes.size(), activeProbes->bricks.size(),
                        double(activeProbes->StorageBytes()) / 1048576.);
            if (scene->gpu->ProbeSunUnavailable())
                ImGui::TextWrapped("Sun bounce requires one directional light.");
            else if (scene->gpu->ProbeSunOutOfRange())
                ImGui::TextWrapped("Sun bounce uses the nearest point on the baked arc. Drag the mint handle to align the light.");
            auto& view = views.at(focused);
            if (bakedPRT)
            {
                if (ImGui::Checkbox("Specular sky occlusion", &view.config.probeSpecularOcclusion))
                    view.rebuild = true;
                ImGui::SetItemTooltip("Applies to all PRT volumes in this viewport.");
            }
            else
                ImGui::TextDisabled("Static probes have no specular sky occlusion.");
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
        if (activeProbes && !scene->ProbeGridMatches(s))
            ImGui::TextWrapped("Bounds or resolution changed. Lighting and gizmos still use the last bake.");
        if (showProbeSpheres || showProbeBricks)
        {
            ImGui::DragFloat("Draw distance", &probeDistance, .25f, .1f, 10000.f, "%.1f m", ImGuiSliderFlags_AlwaysClamp);
            if (showProbeSpheres)
            {
                ImGui::SliderFloat("Sphere radius", &probeRadius, 2.f, 16.f, "%.1f px");
                ImGui::TextWrapped("Red marks invalid probes. Gold rings and lines show relocation from the grid.");
            }
            if (showProbeBricks)
                ImGui::TextWrapped("Blue shows the base grid, orange 3x and green 9x refinement.");
        }
        ImGui::SeparatorText("Next bake");
        ImGui::BeginDisabled(busy || still || !loads.empty());
        ImGui::Checkbox("Precompute Radiance Transfer (PRT)", &s.precomputeRadianceTransfer);
        ImGui::SetItemTooltip("Stores sky visibility and diffuse transfer for changing environments. "
                              "Uses the full path budget and more memory.");
        if (s.precomputeRadianceTransfer)
        {
            ImGui::TextWrapped("Enables sky relighting and specular sky occlusion.");
            ImGui::SliderFloat("Sun half arc", &s.sunHalfArc, 0, 90, "%.1f degrees");
            ImGui::SetItemTooltip("Zero keeps bounced sunlight fixed. For a moving sun, use one directional light. "
                                  "Its current direction is the midpoint of the arc.");
        }
        else
        {
            s.sunHalfArc = 0;
            ImGui::TextWrapped("Static lighting uses the current sky and sun. No specular sky occlusion.");
        }
        if (activeProbes && s.precomputeRadianceTransfer != bakedPRT)
            ImGui::TextWrapped("Bake selected to replace the current %s bake.", ProbeBakeMode(*activeProbes));
        ImGui::SeparatorText("Placement and sampling");
        ImGui::TextWrapped("Bakes visible rigid meshes, lights and sky. Glass uses approximate coverage. "
                           "Specular and volume bounces are omitted.");
        if (ImGui::Button("Fit scene"))
            grid = FitGrid(*scene, grid.counts);
        ImGui::SameLine();
        ImGui::BeginDisabled(selection.rows.empty());
        if (ImGui::Button("Fit selection"))
        {
            auto box = FSerializedBounds::Empty();
            for (auto& instance : scene->instances)
            {
                auto& node = scene->nodes[instance.node];
                if (!node.visible)
                    continue;
                for (int i = instance.node; i >= 0; i = scene->nodes[i].parent)
                    if (selection.ContainsNode(i))
                    {
                        box += scene->meshes[instance.mesh].Bounds(node.world);
                        break;
                    }
            }
            if (box.IsValid())
            {
                // Keep receiving surfaces beyond the feathered band.
                float margin = s.blend + std::max(.25f, s.spacing);
                grid.lower = box.min - margin;
                grid.upper = box.max + margin;
                showProbeBounds = true;
            }
            else
                error = "Select at least one visible mesh or its parent.";
        }
        ImGui::SetItemTooltip(
            "Include selected meshes and descendants, plus space for the edge blend and a base cell.");
        ImGui::EndDisabled();
        ImGui::DragFloat3("Minimum", &grid.lower.x, .02f);
        ImGui::DragFloat3("Maximum", &grid.upper.x, .02f);
        bool automatic = s.spacing > 0;
        if (ImGui::Checkbox("World-space spacing", &automatic))
            s.spacing = automatic ? 2.f : 0.f;
        if (automatic)
        {
            ImGui::DragFloat("Base spacing", &s.spacing, .01f, .01f, 10000.f, "%.3f m", ImGuiSliderFlags_AlwaysClamp);
            grid.SetSpacing(s.spacing);
            ImGui::Text("Resolution    %u x %u x %u", grid.counts.x, grid.counts.y, grid.counts.z);
        }
        else
        {
            int3 counts(grid.counts);
            if (ImGui::InputInt3("Resolution", &counts.x))
                grid.counts = uint3(clamp(counts, int3(2), int3(1 << 20)));
        }
        ImGui::SliderInt("Subdivision levels", &s.levels, 0, 2);
        if (s.levels && automatic)
        {
            ImGui::DragFloat("Minimum spacing", &s.minimumSpacing, .005f, .001f, 10000.f, "%.3f m",
                             ImGuiSliderFlags_AlwaysClamp);
            ImGui::SetItemTooltip(
                "Limit 3x refinement steps using nominal spacing. Bounds round the base grid up to whole cells.");
            ImGui::Text("Finest target    %.3f m", s.spacing / (s.Depth() == 2 ? 9 : s.Depth() == 1 ? 3 : 1));
        }
        int samples = int(s.samples), bounces = int(s.bounces);
        if (ImGui::InputInt("Paths per probe", &samples, 64, 1024))
            s.samples = std::clamp(samples, 1, 1 << 20);
        if (ImGui::SliderInt("Bounces", &bounces, 1, 8))
            s.bounces = uint32_t(bounces);
        if (s.Depth())
        {
            int budget = int(s.maxProbes);
            if (ImGui::InputInt("Probe cap (0 = 4x)", &budget))
                s.maxProbes = uint32_t(std::clamp(budget, 0, 1 << 20));
            s.visibility = true;
        }
        else
            ImGui::Checkbox("Probe-to-surface visibility", &s.visibility);
        int lightSampler = int(s.lightSamplerMode);
        if (ImGui::Combo("Light sampler", &lightSampler, "Light BVH\0Uniform (reference)\0"))
            s.lightSamplerMode = LightSampler(lightSampler);
        ImGui::SetItemTooltip("Selects lights for this volume's bake, including surface cache training.\n"
                              "Sky visibility and the relightable sun are sampled separately.");
        ImGui::Checkbox("Diffuse surface cache", &s.surfaceCache);
        ImGui::SetItemTooltip("Shares indirect bounces across probes. Adds 50%% training paths when bounces > 0.\n"
                              "Can soften lighting across nearby surfaces. The cache is discarded after baking.");
        if (!s.precomputeRadianceTransfer)
        {
            ImGui::Checkbox("Adaptive sampling", &s.adaptiveSampling);
            if (s.visibility)
                ImGui::Checkbox("Filter visible neighbors", &s.filter);
        }
        uint32_t cap = s.Depth() ? std::min(1u << 20, s.maxProbes ? s.maxProbes : grid.Size() * 4) : grid.Size();
        auto bytes = sizeof(FProbeSH) + (s.visibility ? sizeof(FProbeVisibility) : 0) +
            (s.precomputeRadianceTransfer ? sizeof(FProbeTransfer) : 0) + (s.sunHalfArc ? sizeof(FProbeSun) : 0);
        ImGui::Text("%u base probes, up to %.2f MiB", grid.Size(),
                    (double(cap) * bytes + (s.visibility ? grid.Size() * 4. : 0) +
                     (s.Depth() ? std::min(grid.Size() * (s.Depth() == 2 ? 28u : 1u), cap / 8) * 364. : 0)) /
                        1048576.);
        if (grid != previousGrid && !scene->SetProbeWorldGrid(s, grid))
            error = "Give the probe volume and its parents nonzero scale.";
        if (before != s)
            RecordProbeEdit("Edit probe volume");
        bool rt = device->GetCapabilities().raytracingInline;
        ImGui::BeginDisabled(!CanBakeProbes());
        if (ImGui::Button("Bake selected"))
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
            if (ImGui::Button("Freeze"))
            {
                FProbeVolume frozen = *activeProbes;
                if (scene->gpu->FreezeProbes(frozen))
                    pendingProbes.emplace(std::move(frozen));
                else
                    error = "Freezing sun transfer requires one directional light.";
            }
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
            UI::TimedProgressBar({jobTimer.Elapsed(), probeBake.Progress()}, ImGui::GetContentRegionAvail().x,
                                 ImGui::GetFrameHeight());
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
        else if (cap < grid.Size())
            ImGui::TextWrapped("Increase the probe cap or base spacing to fit the base grid.");
        else if (!grid.Size())
            ImGui::TextWrapped("Use increasing bounds and at most 1,048,576 probes.");
        ImGui::End();
    }

    void Workspace::PublishProbes()
    {
        auto& regions = scene->probeRegions;
        size_t count = 0;
        for (auto& r : regions)
            count += r.field && scene->ProbeVisible(r);
        if (count == publishedProbes.size() &&
            std::ranges::all_of(publishedProbes,
                                [&](auto& p)
                                {
                                    if (p.index >= regions.size())
                                        return false;
                                    auto& r = regions[p.index];
                                    return scene->ProbeVisible(r) && r.field == p.field && r.priority == p.priority &&
                                        r.blend == p.blend;
                                }))
            return;

        // Keep the committed table intact until every new field is resident.
        auto& gpu = *scene->gpu;
        std::vector<PublishedProbe> next;
        for (size_t i = 0; i < regions.size(); ++i)
            if (auto& r = regions[i]; r.field && scene->ProbeVisible(r))
                next.push_back({r.field, r.priority, r.blend, i});
        std::sort(next.begin(), next.end(), [](auto& a, auto& b)
                  { return a.priority == b.priority ? a.index > b.index : a.priority > b.priority; });
        Vector<ProbeVolumeHandle> handles(GLOBAL_ALLOC), added(GLOBAL_ALLOC);
        Vector<float> blends(GLOBAL_ALLOC);
        auto old = scene->probeHandles;
        for (auto& p : next)
        {
            ProbeVolumeHandle handle;
            for (size_t i = 0; i < publishedProbes.size(); ++i)
                if (old[i].IsValid() && publishedProbes[i].field == p.field)
                {
                    handle = old[i];
                    old[i] = {};
                    break;
                }
            if (!handle.IsValid())
            {
                if (gpu.Upload(*p.field, handle) != GPUScene::Result::Ready)
                {
                    for (auto h : added)
                        gpu.Retire(h);
                    error = Format("Could not upload probe volume '{}'.", regions[p.index].name);
                    return;
                }
                added.push_back(handle);
            }
            handles.push_back(handle);
            blends.push_back(p.blend);
        }
        bool changedCoverage = next.empty() != publishedProbes.empty();
        scene->probeHandles = std::move(handles);
        scene->probeBlends = std::move(blends);
        publishedProbes = std::move(next);
        scene->Commit();
        if (changedCoverage)
            ConfigureViews(true);
        for (auto h : old)
            if (h.IsValid())
                gpu.Retire(h);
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
        auto* target = &SelectedProbe();
        if (bakingRegion && bakingRegion->node >= 0 && (requestProbeBake || probeBake.Active()))
        {
            auto i = scene->ProbeIndex(bakingRegion->node);
            if (i >= 0)
                target = &scene->probeRegions[i];
        }
        auto& region = *target;
        if ((requestProbeBake || probeBake.Active()) &&
            (!bakingRegion || *bakingRegion != region || bakingGrid != scene->ProbeWorldGrid(region) ||
             !scene->ProbeVisible(region)))
        {
            probeBake.Cancel();
            requestProbeBake = false;
            error = "Probe volume changed during baking. Restart the bake.";
        }
        if (requestProbeBake && !dirty)
        {
            requestProbeBake = false;
            auto mask = scene->ProbeContributors();
            ProbeBakeSettings settings{.grid = bakingGrid,
                                       .samples = region.samples,
                                       .bounces = region.bounces,
                                       .contributors = mask,
                                       .visibility = region.visibility,
                                       .adaptive = region.Depth() > 0,
                                       .adaptiveSampling = region.adaptiveSampling,
                                       .filter = region.filter,
                                       .precomputeRadianceTransfer = region.precomputeRadianceTransfer,
                                       .surfaceCache = region.surfaceCache,
                                       .lightSamplerMode = region.lightSamplerMode,
                                       .subdivisionLevels = uint32_t(region.Depth()),
                                       .maxProbes = region.maxProbes,
                                       .sunHalfArc = region.sunHalfArc};
            if (!probeBake.Begin(device, *pipelineCache, jobs.get(), gpu, settings, error))
                return;
        }
        const bool baking = probeBake.Active();
        if (baking)
        {
            if (!probeBake.Advance(gpu, error) || !probeBake.Complete())
                return;
            FProbeVolume result;
            if (!probeBake.Finish(result, error))
                return;
            pendingProbes.emplace(std::move(result));
        }
        if (!requestProbeBake)
            bakingRegion.reset();
        if (pendingProbes || clearProbes)
        {
            FinishEdit();
            if (pendingProbes)
            {
                bool imported = std::exchange(importingProbe, false);
                uint64_t key = scene->ProbeSourceHash(*pendingProbes);
                if (pendingProbes->sourceHash && pendingProbes->sourceHash != key)
                {
                    pendingProbes.reset();
                    error = "This probe file belongs to a different scene or lighting setup.";
                    return;
                }
                pendingProbes->sourceHash = key;
                if (imported)
                {
                    auto importedRegion = region;
                    importedRegion.Adopt(*pendingProbes);
                    if (!scene->SetProbeWorldGrid(importedRegion, pendingProbes->grid))
                    {
                        pendingProbes.reset();
                        error = "Give the probe volume and its parents nonzero scale.";
                        return;
                    }
                    region = std::move(importedRegion);
                }
                else if (region.field && !region.field->transfer.empty() && pendingProbes->transfer.empty())
                {
                    region.precomputeRadianceTransfer = false;
                    region.sunHalfArc = 0;
                }
                region.field = std::make_shared<FProbeVolume>(std::move(*pendingProbes));
                pendingProbes.reset();
            }
            else
                region.field.reset();
            scene->probeIssue.clear();
            RecordProbeEdit(clearProbes ? "Clear probe volume" : "Set probe volume");
            clearProbes = false;
            FinishEdit();
        }
        PublishProbes();
        if (baking)
        {
            jobTimer.Pause();
            completedTask = "Bake";
        }
    }
} // namespace Editor
