#include "LightmapInspector.hpp"
#include <Core/Hash.hpp>
#include <Math/Quantize.hpp>
#include <RenderCore/ImmediateContext.hpp>
#include <atomic>
#include <Asset/Importer/Mesh.hpp>
#include <bc7decomp.h>
#include "Style.hpp"
#include "Workspace.hpp"
#include "SceneJob.hpp"

namespace Editor
{
    struct PreviewAtlas
    {
        RHIDeviceScopedHandle<RHIBuffer> texels;
        SharedPtr<const LightmapResult> data;
        size_t coverage{};
        double seconds{};
    };

    struct LightmapPreview
    {
        SharedPtr<const FLightmap> field;
        uint32_t size{}, samples{}, bounces{};
        size_t receivers{};
        SharedPtr<PreviewAtlas> atlas;
        RHIDeviceScopedHandle<RHIBuffer> bindings;
        uint64_t layout{};
        size_t coverage{};
        double seconds{};
    };

    // The import worker owns a private CPU snapshot. Dropping a cancelled job
    // never releases GPU objects on the worker or publishes partial results.
    struct LightmapWork
    {
        Vector<SharedPtr<const Asset::Mesh>> originals{GLOBAL_ALLOC};
        Vector<UniquePtr<CookedGeometry>> uploads{GLOBAL_ALLOC};
        struct Pixel
        {
            FLightmapTexel sh;
            uint32_t unlit;
        };
        static_assert(sizeof(Pixel) == 32);

        Asset::FImportedScene source;
        LightmapResult result;
        Vector<FLightmapSurface> surfaces{GLOBAL_ALLOC};
        size_t coverage{};
        Vector<Pixel> pixels{GLOBAL_ALLOC};
        String error;
        std::atomic<bool> cancelled{};
        std::atomic<const char*> stage{"Preparing materials"};
    };

    struct LightmapJob
    {
        enum Step
        {
            Waiting,
            Preparing,
            Uploading,
            Tracing,
            Resolving,
            Publishing
        } step{Waiting};
        uint64_t stamp{};
        double setupSeconds{};
        SharedPtr<LightmapWork> work = ConstructShared<LightmapWork>(GLOBAL_ALLOC);
        JobHandle worker;
        UniquePtr<GPUScene> scene;
        LightmapBake bake;
        LightmapBakeSettings settings;
        LightmapPreview preview;
        UniquePtr<ImmediateUpload> upload;
        size_t uploadValue{};

        ~LightmapJob()
        {
            // A cancelled copy still owns both buffers until the transfer completes.
            if (upload)
                upload->WaitIdle();
        }
    };

    bool Workspace::BakeModeLocked() const
    {
        return lightmapJob || requestProbeBake || probeBake.Active() || reflectionBakeTarget;
    }

    void Workspace::SetBakeMode(BakeMode mode)
    {
        if (mode == bakeMode || BakeModeLocked())
            return;
        bakeMode = mode;
        if (scene && !game)
        {
            bool const enabled = mode != BakeMode::APV;
            if (scene->lightmap.enabled != enabled)
            {
                FinishEdit();
                scene->lightmap.enabled = enabled;
                history.Commit(*scene, "Set Bake Mode", Fields(Section::Settings));
            }
        }
        if (showProbes || showLightmapper)
            OpenBakeSettings();
        auto& v = views.at(focused);
        v.SetPipeline(Pipeline::Raster);
        v.SetDisplay(Display::Rendered);
        selectedPass = -1;
        probeDrag = {};
    }

    void Workspace::DrawBakeMode()
    {
        ImGui::BeginDisabled(BakeModeLocked());
        if (ImGui::BeginCombo("##BakeMode", bakeModeNames[int(bakeMode)]))
        {
            for (auto choice : {BakeMode::APV, BakeMode::Lightmap, BakeMode::Unlit})
            {
                if (ImGui::Selectable(bakeModeNames[int(choice)], bakeMode == choice))
                    SetBakeMode(choice);
                if (bakeMode == choice)
                    ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Choose the viewport lighting mode, Bake action and settings panel.");
    }

    void Workspace::OpenBakeSettings()
    {
        showProbes = bakeMode == BakeMode::APV;
        showLightmapper = !showProbes;
        focusBakeSettings = true;
    }

    bool Workspace::CanBakeLightmap() const
    {
        return scene && !game && !still && !playing && loads.empty() && !BakeModeLocked() && !viewCheckpoint &&
            !(environmentFailed && scene->environmentMap && scene->useEnvironmentMap) && !scene->instanceNodes.empty() && device->GetCapabilities().raytracingInline;
    }

    static LightmapBakeSettings ConfigureBake(SceneLightmap const& authored, FLightmap& map)
    {
        map.size = authored.size;
        map.samples = authored.samples;
        map.bounces = authored.bounces;
        auto settings = authored.settings;
        if (!authored.adaptiveTraining)
            settings.targetCacheRSE = 0;
        if (!authored.adaptiveGather)
            settings.targetGatherRSE = 0;
        settings.minSamples = std::min(settings.minSamples, map.samples);
        return settings;
    }

    void Workspace::RequestLightmap()
    {
        if (!CanBakeLightmap() || !CheckBakeMipBudget("Lightmap bake"))
            return;
        lightmapJob = ConstructShared<LightmapJob>(GLOBAL_ALLOC);
        lightmapJob->settings = ConfigureBake(scene->lightmap, lightmapJob->work->result.map);
        completedTask = nullptr;
        completedPaths = 0;
        jobTimer.Start();
        lightmapStatus.clear();
        auto& v = views.at(focused);
        v.SetPipeline(Pipeline::Raster);
        v.SetDisplay(Display::Rendered);
    }

    SharedPtr<const LightmapResult> Workspace::LightmapData() const
    {
        return lightmap ? lightmap->atlas->data : nullptr;
    }

    void Workspace::ClearLightmap(bool dropCache)
    {
        lightmapInspector.reset();
        lightmap.reset();
        lightmapStatus.clear();
        if (dropCache)
        {
            lightmapAtlases.clear();
            stagedLightmapData = {};
        }
    }

    void Workspace::DrawLightmapper()
    {
        ImGui::SetNextWindowSize({UI::Pixels(406), std::min(UI::Pixels(740), ImGui::GetMainViewport()->WorkSize.y * .86f)},
                                 ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSizeConstraints({UI::Pixels(310), UI::Pixels(220)}, {FLT_MAX, FLT_MAX});
        if (!ImGui::Begin("Lightmapper", &showLightmapper))
        {
            ImGui::End();
            return;
        }
        auto& lm = scene->lightmap;
        auto const before = lm;
        if ((!lightmap && !lightmapJob) || ImGui::CollapsingHeader("Bake settings"))
        {
            ImGui::BeginDisabled(bool(lightmapJob) || bool(game));
            const auto& style = ImGui::GetStyle();
            const float width = ImGui::GetContentRegionAvail().x;
            const float half = (width - style.ItemSpacing.x) * .5f;
            const float right = ImGui::GetCursorPosX() + half + style.ItemSpacing.x;
            // Leave room for the largest sample count and both step buttons.
            const float sampleWidth = ImGui::CalcTextSize("1048576").x +
                2 * (style.FramePadding.x + ImGui::GetFrameHeight() + style.ItemInnerSpacing.x);
            const bool paired = half >= sampleWidth + style.ItemInnerSpacing.x + ImGui::CalcTextSize("Paths / texel").x;
            const float column = paired ? half : width;
            auto samples = [](const char* label, auto& value, int limit)
            {
                int n = int(value);
                if (ImGui::InputInt(label, &n, 64, 256))
                    value = std::clamp(n, 1, limit);
            };
            auto target = [](const char* label, float& value)
            {
                float percent = value * 100;
                if (ImGui::DragFloat(label, &percent, .1f, .01f, 100.f, "%.2f%%", ImGuiSliderFlags_AlwaysClamp))
                    value = percent / 100;
            };
            ImGui::PushItemWidth(column - ImGui::CalcTextSize("Atlas size").x - style.ItemInnerSpacing.x);
            if (ImGui::BeginCombo("Atlas size", Format("{} x {}", lm.size, lm.size).c_str()))
            {
                for (uint32_t n : {128u, 256u, 512u, 1024u, 2048u, 4096u})
                    if (ImGui::Selectable(Format("{} x {}", n, n).c_str(), lm.size == n))
                        lm.size = n;
                ImGui::EndCombo();
            }
            if (paired)
                ImGui::SameLine(right);
            int bounces = int(lm.bounces);
            if (ImGui::SliderInt("Bounces", &bounces, 0, 16))
                lm.bounces = uint32_t(bounces);
            ImGui::PopItemWidth();

            auto& settings = lm.settings;
            ImGui::BeginDisabled(!lm.bounces);
            ImGui::Checkbox("Diffuse surface cache", &settings.surfaceCache);
            ImGui::SetItemTooltip(
                "Share indirect diffuse paths across receivers. Coarse cells can blur or leak lighting.");
            if (settings.surfaceCache)
            {
                const bool compact = column - style.ItemInnerSpacing.x - sampleWidth <
                    ImGui::CalcTextSize("Training paths per texel").x;
                const char* trainingLabel = compact ? "Paths / texel" : "Training paths per texel";
                ImGui::SetNextItemWidth(column - ImGui::CalcTextSize(trainingLabel).x - style.ItemInnerSpacing.x);
                samples(trainingLabel, settings.trainingSamples, 1 << 20);
                ImGui::SetItemTooltip("Initial training paths per covered texel.");
                if (paired)
                    ImGui::SameLine(right);
                const char* cacheLabel = compact ? "Cache RSE" : "Cache target RSE";
                const float labelWidth = ImGui::CalcTextSize(compact ? "Cache cell size" : cacheLabel).x;
                ImGui::PushItemWidth(column - labelWidth - style.ItemInnerSpacing.x);
                ImGui::DragFloat("Cache cell size", &settings.cellSize, .001f, 0.f, 10000.f,
                                 settings.cellSize == 0 ? "Auto" : "%.4f", ImGuiSliderFlags_AlwaysClamp);
                ImGui::SetItemTooltip("World units. Set to zero to fit the grid to the receiver bounds.");
                ImGui::Checkbox("Adaptive training", &lm.adaptiveTraining);
                if (lm.adaptiveTraining)
                {
                    if (paired)
                        ImGui::SameLine(right);
                    target(cacheLabel, settings.targetCacheRSE);
                    ImGui::SetItemTooltip("Relative standard error of each surface cell's mean RGB continuation.\n"
                                          "Refine in 64-path blocks, up to 1024 extra paths per occupied cell.\n"
                                          "Does not change the initial path count or the gather target.");
                }
                ImGui::PopItemWidth();
            }
            ImGui::EndDisabled();

            constexpr auto tableFlags = ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoSavedSettings;
            const float toggleWidth = ImGui::GetFrameHeight() + style.ItemInnerSpacing.x +
                ImGui::CalcTextSize("Adaptive gather").x + 2 * style.CellPadding.x;
            const int toggles = std::clamp(int(width / toggleWidth), 1, 3);
            if (ImGui::BeginTable("##GatherOptions", toggles, tableFlags))
            {
                ImGui::TableNextColumn();
                ImGui::Checkbox("Guided gather", &settings.guidedGather);
                ImGui::SetItemTooltip("Use the first 64 samples per texel to find bright directions.\n"
                                      "Nearby texels share the guide. Only subsequent gather rays are redirected.");
                if (settings.guidedGather)
                {
                    ImGui::TableNextColumn();
                    ImGui::Checkbox("Guide feedback", &settings.guideFeedback);
                    ImGui::SetItemTooltip("Update the guide after 256, 1024 and 4096 samples if more rays remain.\n"
                                          "Uses existing gather paths. No extra training rays.");
                }
                ImGui::TableNextColumn();
                ImGui::Checkbox("Adaptive gather", &lm.adaptiveGather);
                ImGui::EndTable();
            }

            const float cell = width / 3 - 2 * style.CellPadding.x;
            const bool stacked = cell < sampleWidth;
            if (!lm.adaptiveGather)
            {
                ImGui::SetNextItemWidth(-ImGui::CalcTextSize("Samples per texel").x - style.ItemInnerSpacing.x);
                samples("Samples per texel", lm.samples, 1 << 20);
            }
            else if (ImGui::BeginTable("##GatherSettings", stacked ? 2 : 3, tableFlags | ImGuiTableFlags_BordersInnerV))
            {
                const bool compact = cell < ImGui::CalcTextSize("Maximum samples per texel").x;
                const char* maximum = compact ? "Max samples/texel" : "Maximum samples per texel";
                const char* minimum = compact ? "Min samples/texel" : "Minimum samples per texel";
                if (!stacked)
                {
                    ImGui::TableSetupColumn(maximum);
                    ImGui::TableSetupColumn(minimum);
                    ImGui::TableSetupColumn("Gather target RSE");
                    ImGui::TableHeadersRow();
                }
                auto parameter = [stacked](const char* label)
                {
                    ImGui::TableNextColumn();
                    if (stacked)
                    {
                        ImGui::AlignTextToFramePadding();
                        ImGui::TextUnformatted(label);
                        ImGui::TableNextColumn();
                    }
                    ImGui::SetNextItemWidth(-FLT_MIN);
                };
                parameter(maximum);
                samples("##Maximum", lm.samples, 1 << 20);
                settings.minSamples = std::min(settings.minSamples, lm.samples);
                parameter(minimum);
                samples("##Minimum", settings.minSamples, int(lm.samples));
                ImGui::SetItemTooltip("Minimum samples per texel. Checks start after four complete 64-path blocks.");
                parameter("Gather target RSE");
                target("##GatherTargetRSE", settings.targetGatherRSE);
                ImGui::SetItemTooltip("Relative standard error per texel over complete 64-path blocks.\n"
                                      "L0, L1 and the cosine reference must each pass the relative or absolute test.\n"
                                      "Absolute tolerance %.2g. Excludes cache error.", settings.absoluteError);
                ImGui::EndTable();
            }
            ImGui::EndDisabled();
            ImGui::TextDisabled("One atlas for visible rigid GI contributors.");
        }
        if (before != lm)
            Edited("Edit Lightmapper", Fields(Section::Settings));
        ImGui::BeginDisabled(!CanBakeLightmap());
        if (ImGui::Button("Bake lightmap", {-FLT_MIN, 0}))
            RequestLightmap();
        ImGui::EndDisabled();
        if (lightmapJob)
        {
            if (ImGui::Button("Cancel", {-FLT_MIN, 0}))
                CancelLightmap();
            if (lightmapJob)
            {
                auto p = LightmapProgress();
                auto width = ImGui::GetContentRegionAvail().x;
                UI::TimedProgressBar(p, width, ImGui::GetFrameHeight());
                if (p.lightmap)
                    UI::DrawLightmapProgress(*p.lightmap, width);
            }
        }
        else if (lm.field || lightmap)
        {
            const bool canExport = lightmap && !lightmap->atlas->data->charts.empty() && !lightmapExport;
            UI::ButtonRow actions(2);
            ImGui::BeginDisabled(!canExport);
            if (actions.Button(lightmapExport ? "Exporting..." : "Export..."))
                ImGui::OpenPopup("Export lightmap");
            ImGui::EndDisabled();
            ImGui::BeginDisabled(bool(game));
            if (actions.Button("Clear result"))
            {
                FinishEdit();
                ClearLightmap(false);
                lm.field.reset();
                lm.sceneHash = 0;
                scene->lightmapIssue.clear();
                history.Commit(*scene, "Clear Lightmap", Fields(Section::Settings));
                for (auto& [id, v] : views)
                    if (v.lightmap)
                        v.rebuild = true;
            }
            ImGui::EndDisabled();
        }
        else if (!device->GetCapabilities().raytracingInline)
            ImGui::TextWrapped("Baking requires inline ray tracing.");
        else if (!CanBakeLightmap())
            ImGui::TextWrapped("Pause playback, finish other jobs and make a mesh visible to bake.");
        ImGui::Separator();
        ImGui::BeginDisabled(bool(lightmapJob) || bool(game));
        if (ImGui::RadioButton("Lightmap", bakeMode == BakeMode::Lightmap))
            SetBakeMode(BakeMode::Lightmap);
        ImGui::SameLine();
        if (ImGui::RadioButton("Unlit", bakeMode == BakeMode::Unlit))
            SetBakeMode(BakeMode::Unlit);
        ImGui::EndDisabled();
        if (bakeMode == BakeMode::Lightmap)
        {
            ImGui::SameLine();
            ImGui::Checkbox("Lighting only", &lightmapOnly);
            ImGui::SetItemTooltip("Evaluate directional SH without material color or emission.");
        }

        ImGui::SliderFloat("Exposure", &lightmapEV, -8.f, 8.f, "%+.2f EV", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("Adds to camera exposure in the viewport. Also sets atlas and SDR export exposure. Right-click to reset.");
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
            lightmapEV = 0;
        if (!scene->lightmapIssue.empty())
            ImGui::TextWrapped("%s", scene->lightmapIssue.c_str());
        if (lightmap)
        {
            auto& m = *lightmap;
            auto& debug = m.atlas->data->debug;
            auto& stats = debug.stats;
            if (lightmapJob)
                ImGui::SeparatorText("Previous bake");
            if (stats.gatherPaths && m.coverage)
                ImGui::Text("%u x %u    %.1f spp    %u bounces", m.size, m.size,
                            double(stats.gatherPaths) / m.coverage, m.bounces);
            else
                ImGui::Text("%u x %u    %u spp    %u bounces", m.size, m.size, m.samples, m.bounces);
            if (stats.adaptive)
                ImGui::Text("%u converged    %zu capped at %u", stats.converged, m.coverage - stats.converged,
                            m.samples);
            if (stats.guidedPaths)
                ImGui::Text("Guided gather    %.1f%% of paths", 100. * stats.guidedPaths / stats.gatherPaths);
            if (stats.feedbackPaths)
                ImGui::Text("Updated guide    %.1f%% of paths", 100. * stats.feedbackPaths / stats.gatherPaths);
            if (stats.trainingPaths)
            {
                ImGui::Text("Surface cache    %.1f%% reuse", 100. * stats.reusedPaths / stats.gatherPaths);
                ImGui::SetItemTooltip("%llu initial paths, %llu extra paths across %u cells",
                                      (unsigned long long)stats.trainingPaths,
                                      (unsigned long long)stats.refinementPaths, stats.refinedCells);
            }
            if (m.seconds > 0)
                ImGui::Text("%zu receivers    %.1f%% coverage    %.2f s", m.receivers,
                            100. * m.coverage / (m.size * m.size), m.seconds);
            else if (m.coverage)
                ImGui::Text("%zu receivers    %.1f%% coverage", m.receivers, 100. * m.coverage / (m.size * m.size));
            else
                ImGui::Text("%zu receivers", m.receivers);
            if (!lightmapJob && stats.gatherPaths)
            {
                bool details = ImGui::CollapsingHeader("Bake diagnostics");
                UI::DrawLightmapProgress(debug, ImGui::GetContentRegionAvail().x, details);
            }
            if (!m.atlas->data->charts.empty())
                DrawLightmapInspector(*this, LightmapData());
        }
        else
            ImGui::TextDisabled("Base colors until the first bake.");
        if (!lightmapStatus.empty())
            ImGui::TextWrapped("%s", lightmapStatus.c_str());
        if (!lightmap)
            ImGui::TextWrapped("Lightmap keeps specular highlights and excluded lights live. "
                               "Turn off Contribute to baked GI on deformable meshes and curves. "
                               "Still renders keep their original lighting.");
        ImGui::End();
    }

    namespace
    {
        // Project assets can have BC7-backed CPU images. Decode only mip zero
        // for the same CPU material evaluation used by the standalone exporter.
        bool DecodeImage(Asset::SceneTexture& t)
        {
            auto& src = *t.image;
            auto fmt = src.GetFormat();
            if (fmt != RHIResourceFormat::Bc7Srgb && fmt != RHIResourceFormat::Bc7Unorm)
                return true;
            uint32_t w = src.GetWidth(), h = src.GetHeight();
            auto result = ConstructShared<FTexture>(GLOBAL_ALLOC, GLOBAL_ALLOC);
            result->Initialize(fmt == RHIResourceFormat::Bc7Srgb ? RHIResourceFormat::R8G8B8A8Srgb
                                                                 : RHIResourceFormat::R8G8B8A8Unorm,
                               RHITextureDimension::E2D, w, h);
            result->bytes.resize(size_t(w) * h * 4);
            size_t offset = 0;
            for (uint32_t y = 0; y < h; y += 4)
                for (uint32_t x = 0; x < w; x += 4, offset += 16)
                {
                    bc7decomp::color_rgba block[16];
                    if (offset + 16 > src.bytes.size() || !bc7decomp::unpack_bc7(src.bytes.data() + offset, block))
                        return false;
                    for (uint32_t j = 0; j < 4 && y + j < h; ++j)
                        std::memcpy(result->bytes.data() + ((y + j) * w + x) * 4, block + 4 * j,
                                    4 * std::min(4u, w - x));
                }
            t.image = std::move(result);
            return true;
        }

        bool Snapshot(Scene const& scene, LightmapWork& work, String& error)
        {
            auto& source = work.result.snapshot;
            source.environment = scene.environment;
            source.environmentPower = scene.environmentPower;
            auto node = [&](int index)
            {
                auto& n = source.nodes.emplace_back(scene.nodes[index]);
                n.parent = -1; // The committed world transform is already resolved.
                return int(source.nodes.size() - 1);
            };
            for (auto& l : scene.lights)
                if (l.contributeGI && scene.nodes[l.node].visible)
                    source.lights.emplace_back(l).node = node(l.node);

            Map<const Asset::Mesh*, uint32_t> remap(GLOBAL_ALLOC);
            Vector<int> materials(scene.materials.size(), -1, GLOBAL_ALLOC);
            Vector<uint32_t> textures(scene.textures.size(), UINT32_MAX, GLOBAL_ALLOC);
            // Follow the dense bake table, independently of the viewport's live pick IDs.
            for (auto& inst : scene.instances)
            {
                if (!inst.contributeGI || !scene.nodes[inst.node].visible)
                    continue;
                auto& mesh = scene.meshes[inst.mesh];
                if (!mesh.source || mesh.source->curve || mesh.Deformable() || mesh.source->vertices.empty() ||
                    mesh.source->indices.empty())
                {
                    error =
                        Format("Disable Contribute to baked GI on deformable, curve or unavailable geometry. Check '{}'.",
                               scene.nodes[inst.node].name);
                    return false;
                }
                auto [slot, inserted] = remap.try_emplace(mesh.source.get(), uint32_t(work.result.meshes.size()));
                if (inserted)
                {
                    work.originals.push_back(mesh.source);
                    auto cached = scene.lightmapMeshes.find(mesh.source);
                    work.result.meshes.push_back(cached == scene.lightmapMeshes.end() ? nullptr : cached->second.source);
                }
                auto& material = materials[inst.material];
                if (material < 0)
                {
                    material = int(source.materials.size());
                    auto& m = source.materials.emplace_back(scene.materials[inst.material]);
                    Asset::RemapTextures(m,
                                         [&](uint32_t id)
                                         {
                                             if (textures[id] == UINT32_MAX)
                                             {
                                                 textures[id] = uint32_t(source.textures.size());
                                                 source.textures.push_back(scene.textures[id]);
                                             }
                                             return textures[id];
                                         });
                }
                source.instances.push_back({node(inst.node), material, -1, slot->second});
            }
            if (source.instances.empty())
            {
                error = "Enable Contribute to baked GI on at least one visible rigid mesh.";
                return false;
            }
            return true;
        }

    } // namespace

    bool LightmapResult::Expand(Asset::FImportedScene& scene, String& error, std::atomic<bool> const* cancelled) const
    {
        scene = snapshot;
        for (auto& mesh : meshes)
        {
            if (cancelled && *cancelled)
                return false;
            scene.meshes.push_back(*mesh);
        }
        for (auto& t : scene.textures)
        {
            if (cancelled && *cancelled)
                return false;
            if (!DecodeImage(t))
            {
                error = "Cannot read a BC7 material texture.";
                return false;
            }
        }
        return true;
    }

    namespace
    {
        void Prepare(LightmapWork& work, JobSystem* workers, bool preview = true)
        {
            work.stage = "Cooking lightmap geometry";
            work.uploads.resize(work.originals.size());
            Vector<Asset::Mesh const*> sources(work.originals.size(), nullptr, GLOBAL_ALLOC);
            for (size_t i = 0; i < sources.size(); ++i)
                if (!work.result.meshes[i])
                    sources[i] = work.originals[i].get();
            auto pack = [&](size_t i, Asset::Mesh&& mesh)
            {
                if (preview)
                {
                    auto packed = Asset::PackMesh(mesh);
                    auto& upload = work.uploads[i];
                    upload = ConstructUnique<CookedGeometry>(GLOBAL_ALLOC);
                    upload->mesh = std::move(packed.first);
                    // The upload queue can outlive cancellation of the worker or its owning job.
                    upload->backing = AssetBytes::FromOwned(std::move(packed.second));
                }
                work.result.meshes[i] = ConstructShared<Asset::Mesh>(GLOBAL_ALLOC, std::move(mesh));
            };
            if (!Asset::CookLightmapBatch(sources, workers, work.error, &work.cancelled, pack))
                return;
            work.stage = "Preparing materials";
            auto& src = work.source;
            if (!work.result.Expand(src, work.error, &work.cancelled))
                return;
            work.stage = "Packing receiver rectangles";
            if (!work.cancelled &&
                !Asset::PrepareLightmap(src, Asset::LightmapLayout::Unwrap, work.result.map, work.surfaces, work.error,
                                        &work.cancelled, &work.result.charts) &&
                work.error.empty())
                work.error = "Could not prepare lightmap receivers.";
        }

        void Resolve(LightmapWork& work)
        {
            auto& map = work.result.map;
            auto& src = work.source;
            if (work.cancelled)
                return;
            Asset::PadLightmap(map, work.surfaces, work.result.charts);
            work.coverage = work.surfaces.size();
            work.surfaces = Vector<FLightmapSurface>(GLOBAL_ALLOC);
            if (work.cancelled)
                return;
            auto& image = work.result.unlit;
            if (!Asset::ResolveLightmap(src, map, Asset::LightmapOutput::Unlit, map.size, image, work.error))
            {
                if (work.error.empty())
                    work.error = "Failed to resolve the unlit atlas.";
                return;
            }
            if (work.cancelled)
                return;
            // Drop expanded geometry and decoded textures before allocating the GPU upload copy.
            work.source = {};
            work.pixels.resize(image.size());
            for (size_t i = 0; i < image.size(); ++i)
                work.pixels[i] = {map.texels[i], quantizeRGB9E5(float3(image[i]))};
        }

        // Track live draw IDs independently of the dense bake bindings.
        uint64_t PreviewLayout(Scene const& scene)
        {
            uint64_t layout = kFNV1a64OffsetBasis;
            for (auto& inst : scene.instances)
                if (scene.nodes[inst.node].visible)
                {
                    auto& mesh = scene.meshes[inst.mesh];
                    layout = FNV1a64(layout, inst.motionID, reinterpret_cast<uintptr_t>(mesh.source.get()), mesh.skin,
                                     inst.contributeGI);
                }
            return layout;
        }

        auto BindingBuffer(RHIDevice* device, size_t bytes)
        {
            return device->CreateBuffer({.resource = {.heap = RHIDeviceHeapType::Upload,
                                                      .hostAccess = RHIResourceHostAccess::WriteOnly,
                                                      .shared = true,
                                                      .coherent = true},
                                         .usage = RHIBufferUsageBits::DeviceAddress,
                                         .size = bytes});
        }

        SharedPtr<LightmapPreview> BindPreview(RHIDevice* device, Scene const& scene,
                                               SharedPtr<const FLightmap> const& target,
                                               SharedPtr<PreviewAtlas> const& atlas)
        {
            auto const& data = *atlas->data;
            auto bindings =
                BindingBuffer(device, std::max<size_t>(1, scene.instanceNodes.size()) * sizeof(GSLightmapBinding));
            auto* table = bindings->Map<GSLightmapBinding>();
            size_t receiver = 0, liveID = 0;
            for (auto const& inst : scene.instances)
            {
                if (!scene.nodes[inst.node].visible)
                    continue;
                auto& row = table[liveID++];
                row = {};
                if (!inst.contributeGI)
                    continue;
                auto const& mesh = scene.meshes[inst.mesh];
                if (mesh.Deformable() || !mesh.source || mesh.source->curve)
                    continue;
                if (receiver >= data.map.bindings.size())
                    return nullptr;
                auto const& binding = data.map.bindings[receiver++];
                GeometryHandle geometry = mesh.geometry;
                if (auto it = scene.lightmapMeshes.find(mesh.source); it != scene.lightmapMeshes.end())
                {
                    if (!data.meshes.empty() &&
                        (binding.primitive >= data.meshes.size() || it->second.source != data.meshes[binding.primitive]))
                        return nullptr;
                    geometry = it->second.geometry;
                }
                else if (data.map.meshLocal && !mesh.lightmapCooked)
                    return nullptr;
                row.scaleOffset = float4(binding.scale, binding.offset);
                uint32_t type;
                GSInstanceFlags flags;
                scene.gpu->ResolveGeometry(geometry, row.primitiveOffset, type, flags);
            }
            if (liveID != scene.instanceNodes.size() || receiver != data.map.bindings.size())
                return nullptr;
            auto result = ConstructShared<LightmapPreview>(GLOBAL_ALLOC);
            result->field = target;
            result->atlas = atlas;
            result->bindings = std::move(bindings);
            result->size = data.map.size;
            result->samples = data.map.samples;
            result->bounces = data.map.bounces;
            result->receivers = data.map.bindings.size();
            result->coverage = atlas->coverage;
            result->seconds = atlas->seconds;
            result->layout = PreviewLayout(scene);
            return result;
        }

        void UploadPreview(RHIDevice* device, LightmapJob& job)
        {
            auto& field = job.preview;
            auto& work = *job.work;
            field.atlas = ConstructShared<PreviewAtlas>(GLOBAL_ALLOC);
            // The GBuffer samples four SH texels per fragment. Keep this immutable atlas in device memory.
            size_t bytes = work.pixels.size() * sizeof(LightmapWork::Pixel);
            field.atlas->texels = device->CreateBuffer(
                {.usage = RHIBufferUsageBits::DeviceAddress | RHIBufferUsageBits::TransferDestination, .size = bytes});
            job.upload = ConstructUnique<ImmediateUpload>(GLOBAL_ALLOC, device, bytes);
            auto batch = job.upload->BeginBatch();
            auto* dst = field.atlas->texels.Get();
            std::memcpy(batch.Upload(dst, bytes, 0), work.pixels.data(), bytes);
            batch.Get()->BeginTransition().SetBufferTransition(dst, {.srcAccess = RHIResourceAccessBits::TransferWrite,
                                                                    .dstAccess = RHIResourceAccessBits::ShaderRead,
                                                                    .srcStage = RHIPipelineStageBits::Transfer,
                                                                    .dstStage = RHIPipelineStageBits::FragmentShader})
                .EndTransition();
            batch.End();
            job.uploadValue = batch.CompletionValue();
            work.pixels = Vector<LightmapWork::Pixel>(GLOBAL_ALLOC);
            field.atlas->coverage = work.coverage;
            field.size = work.result.map.size;
            field.samples = work.result.map.samples;
            field.bounces = work.result.map.bounces;
            field.receivers = work.result.map.bindings.size();
            field.coverage = work.coverage;
            field.atlas->data = ConstructShared<LightmapResult>(GLOBAL_ALLOC, std::move(work.result));
        }

        SharedPtr<PreviewAtlas> CreatePreviewAtlas(RHIDevice* device, SharedPtr<const LightmapResult> data)
        {
            auto const& map = data->map;
            Vector<LightmapWork::Pixel> pixels(map.texels.size(), GLOBAL_ALLOC);
            for (size_t i = 0; i < map.texels.size(); ++i)
            {
                float3 unlit = i < data->unlit.size() ? float3(data->unlit[i]) : map.texels[i].Unpack().reference;
                pixels[i] = {map.texels[i], quantizeRGB9E5(unlit)};
            }
            auto atlas = ConstructShared<PreviewAtlas>(GLOBAL_ALLOC);
            const size_t bytes = pixels.size() * sizeof(LightmapWork::Pixel);
            atlas->texels = ImmediateCreateBuffer(
                device, {.usage = RHIBufferUsageBits::DeviceAddress | RHIBufferUsageBits::TransferDestination, .size = bytes},
                pixels.data(), bytes);
            for (auto c : data->charts)
                if (c && !(c & Asset::LightmapPadding))
                    ++atlas->coverage;
            atlas->data = std::move(data);
            return atlas;
        }
    } // namespace

    bool BakeOfflineLightmap(Scene& scene, RHIApplicationHandle<RHIDevice> device, PipelineCache& cache,
                             JobSystem* jobs, String& error)
    {
        LightmapWork work;
        auto& map = work.result.map;
        auto settings = ConfigureBake(scene.lightmap, map);
        if (!Snapshot(scene, work, error))
            return false;
        Prepare(work, jobs, false);
        if (!work.error.empty())
        {
            error = std::move(work.error);
            return false;
        }
        auto receivers = scene.CreateBakeScene(false);
        if (!receivers || receivers->GetInstanceCount() != work.source.instances.size())
        {
            error = "Could not prepare lightmap receivers.";
            return false;
        }
        if (!BakeLightmap(device, cache, jobs, *receivers, work.surfaces, map, error, settings))
            return false;
        Asset::PadLightmap(map, work.surfaces, work.result.charts);
        scene.lightmap.enabled = true;
        scene.lightmap.sceneHash = scene.LightmapSourceHash(map);
        scene.lightmap.field = ConstructShared<FLightmap>(GLOBAL_ALLOC, std::move(map));
        return true;
    }

    void PrepareLoadedLightmap(AssetLoad& load, JobSystem* workers)
    {
        auto const& data = load.data;
        auto const& map = *data.lightmap.field;
        Map<Asset::Mesh const*, uint32_t> remap(GLOBAL_ALLOC);
        Vector<Asset::Mesh const*> sources(GLOBAL_ALLOC);
        bool allCookedOnMeshes = true;
        for (auto const& inst : data.instances)
        {
            if (!inst.contributeGI || !data.nodes[inst.node].visible)
                continue;
            auto const& m = data.meshes[inst.mesh];
            if (m.Deformable() || !m.source || m.source->curve || m.source->vertices.empty() || m.source->indices.empty())
                continue;
            if (!m.lightmapCooked)
                allCookedOnMeshes = false;
            if (!map.meshLocal || m.lightmapCooked)
                continue;
            auto [slot, inserted] = remap.try_emplace(m.source.get(), uint32_t(load.lightmapGeometry.size()));
            if (!inserted)
                continue;
            auto& entry = load.lightmapGeometry.emplace_back();
            entry.original = m.source;
            if (auto cached = load.retainedLightmapMeshes.find(m.source); cached != load.retainedLightmapMeshes.end())
            {
                entry.cooked = cached->second.source;
                entry.handle = cached->second.geometry;
                entry.retained = true;
                sources.push_back(nullptr);
            }
            else
                sources.push_back(m.source.get());
        }
        if (!sources.empty())
        {
            auto pack = [&](size_t i, Asset::Mesh&& mesh)
            {
                auto packed = Asset::PackMesh(mesh);
                auto upload = ConstructShared<CookedGeometry>(GLOBAL_ALLOC);
                upload->mesh = std::move(packed.first);
                upload->backing = AssetBytes::FromOwned(std::move(packed.second));
                load.lightmapGeometry[i].upload = std::move(upload);
                load.lightmapGeometry[i].cooked = ConstructShared<Asset::Mesh>(GLOBAL_ALLOC, std::move(mesh));
            };
            if (!Asset::CookLightmapBatch(sources, workers, load.error, &load.cancelled, pack))
                return;
        }
        if (load.cancelled || allCookedOnMeshes)
            return;

        auto result = ConstructShared<LightmapResult>(GLOBAL_ALLOC);
        result->map = map;
        auto& snap = result->snapshot;
        snap.environment = data.environment;
        snap.environmentPower = data.environmentPower;
        auto addNode = [&](int index)
        {
            auto& n = snap.nodes.emplace_back(data.nodes[index]);
            n.world = data.RestWorld(index);
            n.parent = -1;
            return int(snap.nodes.size() - 1);
        };
        for (auto const& l : data.lights)
            if (l.contributeGI && data.nodes[l.node].visible)
                snap.lights.emplace_back(l).node = addNode(l.node);

        Map<Asset::Mesh const*, uint32_t> meshSlots(GLOBAL_ALLOC);
        Vector<int> materials(data.materials.size(), -1, GLOBAL_ALLOC);
        Vector<uint32_t> textures(data.textures.size(), UINT32_MAX, GLOBAL_ALLOC);
        for (auto const& inst : data.instances)
        {
            if (!inst.contributeGI || !data.nodes[inst.node].visible)
                continue;
            auto const& m = data.meshes[inst.mesh];
            if (m.Deformable() || !m.source || m.source->curve || m.source->vertices.empty() || m.source->indices.empty())
                continue;
            auto [slot, inserted] = meshSlots.try_emplace(m.source.get(), uint32_t(result->meshes.size()));
            if (inserted)
            {
                if (map.meshLocal)
                {
                    auto it = remap.find(m.source.get());
                    if (it == remap.end() || !load.lightmapGeometry[it->second].cooked)
                        return;
                    result->meshes.push_back(load.lightmapGeometry[it->second].cooked);
                }
                else
                    result->meshes.push_back(m.source);
            }
            auto& material = materials[inst.material];
            if (material < 0)
            {
                material = int(snap.materials.size());
                auto& mat = snap.materials.emplace_back(data.materials[inst.material]);
                Asset::RemapTextures(mat, [&](uint32_t id)
                {
                    if (textures[id] == UINT32_MAX)
                    {
                        textures[id] = uint32_t(snap.textures.size());
                        snap.textures.push_back(data.textures[id]);
                    }
                    return textures[id];
                });
            }
            snap.instances.push_back({addNode(inst.node), material, -1, slot->second});
        }
        Asset::FImportedScene expanded;
        String diagnostic;
        if (result->Expand(expanded, diagnostic, &load.cancelled) && !load.cancelled &&
            Asset::MatchesLightmap(expanded, result->map))
        {
            FLightmap layout{.size = map.size, .samples = map.samples, .bounces = map.bounces,
                             .indirectOnly = map.indirectOnly};
            Vector<FLightmapSurface> surfaces(GLOBAL_ALLOC);
            if (Asset::PrepareLightmap(expanded, map.meshLocal ? Asset::LightmapLayout::Unwrap : Asset::LightmapLayout::Auto,
                                       layout, surfaces, diagnostic, &load.cancelled, &result->charts) &&
                layout.bindings == map.bindings)
            {
                layout.texels.resize(result->charts.size());
                Asset::PadLightmap(layout, surfaces, result->charts);
            }
            else
                result->charts.clear();
            if (!map.indirectOnly &&
                !Asset::ResolveLightmap(expanded, result->map, Asset::LightmapOutput::Unlit, map.size, result->unlit,
                                        diagnostic))
                result->unlit.clear();
        }
        if (!load.cancelled)
            load.lightmapData = std::move(result);
    }

    UI::Progress Workspace::LightmapProgress() const
    {
        auto& job = *lightmapJob;
        UI::Progress p{.elapsed = jobTimer.Elapsed(), .fraction = -1., .stage = "Waiting for textures"};
        switch (job.step)
        {
        case LightmapJob::Waiting:
            break;
        case LightmapJob::Preparing:
            p.stage = job.work->stage.load();
            break;
        case LightmapJob::Uploading:
            p.stage = "Uploading lightmap geometry";
            break;
        case LightmapJob::Tracing:
            p.lightmap = &job.work->result.debug;
            p.fraction = job.bake.Progress();
            p.stage = job.bake.Stage();
            p.setupSeconds = job.setupSeconds;
            break;
        case LightmapJob::Resolving:
            p.lightmap = &job.work->result.debug;
            p.stage = "Resolving atlas";
            break;
        case LightmapJob::Publishing:
            p.lightmap = &job.preview.atlas->data->debug;
            p.stage = "Uploading lightmap atlas";
            break;
        }
        return p;
    }

    void Workspace::CancelLightmap()
    {
        if (!lightmapJob)
            return;
        lightmapJob->work->cancelled = true;
        lightmapJob.reset();
        jobTimer.Pause();
        lightmapStatus = "Lightmap bake cancelled.";
    }

    void Workspace::PublishLightmap()
    {
        std::erase_if(lightmapAtlases, [](auto const& entry) { return entry.first.expired(); });
        auto const& target = scene->lightmap.field;
        if (stagedLightmapData.first && stagedLightmapData.first != target)
            stagedLightmapData = {};
        if (!target)
        {
            if (lightmap)
            {
                lightmapInspector.reset();
                lightmap.reset();
                for (auto& [id, v] : views)
                    if (v.lightmap)
                        v.rebuild = true;
            }
            return;
        }
        if (lightmap && lightmap->field == target)
            return;

        SharedPtr<PreviewAtlas> atlas;
        for (auto const& entry : lightmapAtlases)
            if (entry.first.lock() == target)
            {
                atlas = entry.second;
                break;
            }
        if (!atlas)
        {
            SharedPtr<const LightmapResult> data;
            if (stagedLightmapData.first == target)
                data = std::move(stagedLightmapData.second);
            else
            {
                auto fallback = ConstructShared<LightmapResult>(GLOBAL_ALLOC);
                fallback->map = *target;
                data = std::move(fallback);
            }
            stagedLightmapData = {};
            atlas = CreatePreviewAtlas(device.Get(), std::move(data));
            lightmapAtlases.emplace_back(target, atlas);
        }
        auto bound = BindPreview(device.Get(), *scene, target, atlas);
        if (bound != lightmap)
        {
            lightmapInspector.reset();
            lightmap = std::move(bound);
            for (auto& [id, v] : views)
                if (v.LightmapView() || v.lightmap)
                    v.rebuild = true;
        }
    }

    void Workspace::CheckLightmap()
    {
        if (!game && lightmapJob && lightmapJob->step != LightmapJob::Waiting &&
            lightmapJob->stamp != scene->BakeStamp(false))
        {
            CancelLightmap();
            lightmapStatus = "Lightmap bake cancelled because lighting or geometry changed.";
        }
        auto const& target = scene->lightmap.field;
        if (!target)
        {
            if (lightmap)
            {
                lightmapInspector.reset();
                lightmap.reset();
                for (auto& [id, v] : views)
                    if (v.lightmap)
                        v.rebuild = true;
            }
            return;
        }
        if (lightmap && lightmap->field == target && lightmap->layout != PreviewLayout(*scene))
        {
            lightmap = BindPreview(device.Get(), *scene, target, lightmap->atlas);
            for (auto& [id, v] : views)
                if (v.LightmapView() || v.lightmap)
                    v.rebuild = true;
        }
        else if (!lightmap && !game)
        {
            for (auto const& entry : lightmapAtlases)
                if (entry.first.lock() == target)
                {
                    if (auto bound = BindPreview(device.Get(), *scene, target, entry.second))
                    {
                        lightmap = std::move(bound);
                        for (auto& [id, v] : views)
                            if (v.LightmapView())
                                v.rebuild = true;
                    }
                    break;
                }
        }
    }

    void Workspace::AdvanceLightmap()
    {
        auto& job = *lightmapJob;
        auto& work = *job.work;
        auto fail = [&](String reason)
        {
            CancelLightmap();
            lightmapStatus = std::move(reason);
            error = Format("Lightmap bake failed. {}", lightmapStatus);
            showLightmapper = true;
        };
        if (job.step == LightmapJob::Waiting)
        {
            // The scene owns these variants across rebakes. Release stale geometry only
            // between submissions and after any cancelled upload has retired.
            if (scene->gpu->Poll(0) != GPUScene::Result::Ready)
                return;
            Vector<GeometryHandle> stale(GLOBAL_ALLOC);
            std::erase_if(scene->lightmapMeshes, [&](auto& entry)
            {
                if (!entry.first.expired())
                    return false;
                stale.push_back(entry.second.geometry);
                return true;
            });
            if (!stale.empty())
                scene->gpu->Retire(std::move(stale), Vector<TextureHandle>(GLOBAL_ALLOC));
            if (!Snapshot(*scene, work, work.error))
                return fail(work.error);
            job.stamp = scene->BakeStamp(false);
            job.step = LightmapJob::Preparing;
            job.worker = importJobs->CreateJob("Prepare lightmap",
                [data = job.work, workers = importWorkers.get()] { Prepare(*data, workers); });
            return;
        }
        if (job.worker.IsValid())
        {
            if (!job.worker.IsDone())
                return;
            if (job.worker.Status() != JobStatus::Completed)
                return fail("Lightmap worker failed.");
            if (!work.error.empty())
                return fail(work.error);
            job.worker = {};
        }
        if (job.step == LightmapJob::Preparing)
        {
            for (size_t i = 0; i < work.uploads.size(); ++i)
            {
                if (!work.uploads[i])
                    continue;
                auto& upload = *work.uploads[i];
                auto reader = upload.BlobReader();
                GeometryHandle handle;
                if (scene->gpu->Upload(&reader, upload.mesh, handle, GPUScene::MeshUsage::RasterOnly) !=
                    GPUScene::Result::InProgress)
                    return fail("Cannot allocate lightmap geometry.");
                scene->lightmapMeshes[work.originals[i]] = {work.result.meshes[i], handle};
            }
            work.uploads.clear();
            job.step = LightmapJob::Uploading;
        }
        if (job.step == LightmapJob::Uploading)
        {
            if (scene->gpu->Poll(0) != GPUScene::Result::Ready)
                return;
            for (auto& mesh : work.originals)
            {
                auto it = scene->lightmapMeshes.find(mesh);
                if (scene->gpu->Query(it->second.geometry) != GPUScene::Result::Ready)
                {
                    scene->gpu->Retire(Vector<GeometryHandle>({it->second.geometry}, GLOBAL_ALLOC),
                                       Vector<TextureHandle>(GLOBAL_ALLOC));
                    scene->lightmapMeshes.erase(it);
                    return fail("Could not upload lightmap geometry.");
                }
            }
            job.scene = scene->CreateBakeScene(false);
            if (!job.scene || job.scene->GetInstanceCount() != work.source.instances.size())
                return fail("Scene changed before lightmap tracing.");
            if (!job.bake.Begin(device, *pipelineCache, jobs.get(), *job.scene, work.surfaces, work.result.map,
                                work.error, job.settings, &work.result.debug))
                return fail(work.error);
            job.step = LightmapJob::Tracing;
        }
        if (job.step == LightmapJob::Tracing)
        {
            if (!job.bake.Advance(*job.scene, work.error))
                return fail(work.error);
            if (!job.setupSeconds && job.bake.Progress() >= 0)
                job.setupSeconds = jobTimer.Elapsed();
            if (!job.bake.Complete())
                return;
            job.bake.Finish(work.result.map);
            job.scene.reset();
            job.step = LightmapJob::Resolving;
            job.worker = importJobs->CreateJob("Resolve lightmap", [data = job.work] { Resolve(*data); });
            return;
        }
        if (job.step == LightmapJob::Resolving)
        {
            UploadPreview(device.Get(), job);
            job.step = LightmapJob::Publishing;
        }
        if (!job.upload->WaitTimeline(job.uploadValue, 0))
            return;
        jobTimer.Pause();
        job.preview.atlas->seconds = jobTimer.Elapsed();
        auto field = ConstructShared<FLightmap>(GLOBAL_ALLOC, job.preview.atlas->data->map);
        auto result = BindPreview(device.Get(), *scene, field, job.preview.atlas);
        if (!result)
            return fail("Scene receivers changed before publishing the lightmap.");
        auto& debug = result->atlas->data->debug;
        auto& stats = debug.stats;
        LOG(Editor, LogInfo, "Baked lightmap {}x{}, {} receivers, {} texels, {:.1f} spp in {:.3f} s", result->size,
            result->size, result->receivers, result->coverage, double(stats.gatherPaths) / result->coverage,
            result->seconds);
        LOG(Editor, LogInfo, "Lightmap stages: train {:.3f} s, refine {:.3f} s, gather {:.3f} s",
            debug.trainSeconds, debug.refineSeconds, debug.gatherSeconds);
        if (stats.guidedPaths)
            LOG(Editor, LogInfo, "Lightmap guide: {} paths after the 64 spp pilot", stats.guidedPaths);
        if (stats.feedbackPaths)
            LOG(Editor, LogInfo, "Lightmap feedback: {} paths with an updated guide", stats.feedbackPaths);
        if (debug.cacheTarget)
            LOG(Editor, LogInfo, "Lightmap cells: {:.2f}% RSE, {} occupied, {} met, {} black, {} above target, {} at max",
                100 * debug.cacheTarget, stats.occupiedCells, stats.cacheConverged, stats.blackCells,
                stats.CacheLimited(), debug.extraBlocks.back());
        if (stats.trainingPaths)
            LOG(Editor, LogInfo, "Lightmap cache: {} initial, {} refinement, {} reused paths ({:.2f}%)",
                stats.trainingPaths, stats.refinementPaths, stats.reusedPaths,
                100. * stats.reusedPaths / stats.gatherPaths);
        if (stats.adaptive)
            LOG(Editor, LogInfo, "Lightmap gather: {} converged, {} capped at {} spp, {} paths", stats.converged,
                result->coverage - stats.converged, result->samples, stats.gatherPaths);
        FinishEdit();
        scene->lightmap.enabled = true;
        scene->lightmap.field = field;
        scene->lightmap.sceneHash = scene->LightmapSourceHash(*field);
        scene->lightmapIssue.clear();
        if (bakeMode == BakeMode::APV)
            bakeMode = BakeMode::Lightmap;
        lightmapAtlases.emplace_back(field, result->atlas);
        lightmapInspector.reset();
        lightmap = std::move(result);
        completedTask = "Lightmap";
        lightmapJob.reset();
        history.Commit(*scene, "Bake Lightmap", Fields(Section::Settings));
        for (auto& [id, v] : views)
            if (v.LightmapView())
                v.rebuild = true;
    }

    void CameraView::BindLightmap(RendererConfig& cfg)
    {
        // Keep the device addresses alive until the old view graph has finished its submissions.
        builtLightmap = lightmap;
        uint64_t rows = lightmap->bindings->GetBufferAddress();
        uint64_t pixels = lightmap->atlas->texels->GetBufferAddress();
        ubo.lightmapBindingsLo = uint32_t(rows);
        ubo.lightmapBindingsHi = uint32_t(rows >> 32);
        ubo.lightmapTexelsLo = uint32_t(pixels);
        ubo.lightmapTexelsHi = uint32_t(pixels >> 32);
        ubo.lightmapSize = lightmap->size;
        cfg.viewFlags |= ViewFlagsBits::RasterLightmap;
        if (bakeMode == BakeMode::Unlit)
            cfg.viewFlags |= ViewFlagsBits::LightmapUnlit;
        else if (lightingOnly)
            cfg.viewFlags |= ViewFlagsBits::LightmapLightingOnly;
        if (lightmap->atlas->data->map.indirectOnly)
            cfg.viewFlags |= ViewFlagsBits::LightmapIndirectOnly;
    }
} // namespace Editor
