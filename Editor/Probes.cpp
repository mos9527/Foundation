#include "Style.hpp"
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
            grid = FitGrid(*scene, grid.counts);
        bool busy = probeBake.Active() || requestProbeBake;
        if (activeProbes)
        {
            ImGui::Text("%zu probes, %zu bricks, %.2f MiB", activeProbes->probes.size(), activeProbes->bricks.size(),
                        double(activeProbes->StorageBytes()) / 1048576.);
            if (scene->gpu->ProbeSunOutOfRange())
                ImGui::TextWrapped("Sun outside the baked arc. Bounced sunlight is disabled.");
            auto& view = views.at(focused);
            int mode = int(view.config.probeDebug);
            if (ImGui::Combo("View", &mode, "Lit\0Bricks\0Validity\0Weights\0Indirect only\0"))
            {
                view.config.probeDebug = uint32_t(mode);
                view.rebuild = true;
            }
            if (device->GetCapabilities().raytracingInline &&
                ImGui::Checkbox("Exact visibility (RT)", &view.config.probeExactVisibility))
                view.rebuild = true;
        }
        else
            ImGui::TextUnformatted("No baked probes");
        ImGui::TextWrapped("The bake captures visible rigid meshes, lights and sky. Rebuild after changes. Glass uses "
                           "approximate coverage. Specular and volume bounces are omitted.");
        ImGui::BeginDisabled(busy || still || !loads.empty());
        if (ImGui::Button("Fit scene"))
            grid = FitGrid(*scene, grid.counts);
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
        ImGui::BeginDisabled(!rt || !grid.Size() || scene->instanceNodes.empty() || playing);
        if (ImGui::Button("Bake"))
            requestProbeBake = true;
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
                    error = "Cannot freeze outside the supported sun trajectory.";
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
