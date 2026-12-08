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
        auto& grid = probeSettings.grid;
        if (grid.upper == float3(0) && grid.lower == float3(0))
            grid = FitGrid(*scene, grid.counts);
        bool busy = probeBake.Active() || requestProbeBake;
        ImGui::TextUnformatted(activeProbes ? "Static probes active in Rasterizer" : "No baked probes");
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
        ImGui::Text("%u probes   %.2f MiB", grid.Size(), double(grid.Size()) * sizeof(FProbeSH) / 1048576.);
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
            Vector<uint32_t> mask(GLOBAL_ALLOC);
            Vector<uint8_t> animated(scene->nodes.size(), GLOBAL_ALLOC);
            for (auto const& clip : scene->clips)
                for (auto const& channel : clip.channels)
                    if (uint32_t(channel.node) < animated.size())
                        animated[channel.node] = 1;
            for (auto const& instance : scene->instances)
            {
                if (!scene->nodes[instance.node].visible)
                    continue;
                auto const& mesh = scene->meshes[instance.mesh];
                bool fixed = mesh.skin < 0 && !mesh.source->curve;
                for (int i = instance.node; i >= 0 && fixed; i = scene->nodes[i].parent)
                    fixed = !animated[i];
                mask.push_back(fixed);
            }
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
        if (!pendingProbes && !clearProbes)
            return;
        ProbeVolumeHandle next;
        if (pendingProbes)
        {
            if (gpu.Upload(*pendingProbes, next) != GPUScene::Result::Ready)
            {
                pendingProbes.reset();
                error = "Could not upload diffuse probes.";
                return;
            }
            probeSettings.grid = pendingProbes->grid;
        }
        auto old = scene->probeVolume;
        scene->probeVolume = next;
        activeProbes = std::move(pendingProbes);
        pendingProbes.reset();
        clearProbes = false;
        scene->Commit();
        ConfigureViews(true);
        gpu.Retire(old);
    }
} // namespace Editor
