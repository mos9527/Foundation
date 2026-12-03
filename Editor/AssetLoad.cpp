#include <Asset/Importer/Curve.hpp>
#include <Asset/Importer/Gltf.hpp>
#include <Asset/Importer/Mesh.hpp>
#include <Asset/Importer/Parallel.hpp>
#include <glm/gtx/quaternion.hpp>
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    using Result = GPUScene::Result;
    using Kind = AssetLoad::Kind;

    void AssetLoad::Prepare(bool meshShaders, JobSystem* workers)
    {
        if (cancelled)
            return;
        LOG(Editor, LogInfo, "Reading asset {}", path);
        Asset::FImportedScene imported;
        if (kind == Kind::Primitive)
        {
            stage = "Generating primitive";
            GeneratePrimitive();
        }
        else if (kind == Kind::Environment)
        {
            size_t size{};
            UniquePtr<void, decltype(&SDL_free)> bytes(SDL_LoadFile(path.c_str(), &size), &SDL_free);
            if (bytes)
                data.environmentMap =
                    Asset::DecodeEnvironmentMap({static_cast<unsigned char const*>(bytes.get()), size});
            if (!data.environmentMap)
                error = Format("Could not decode environment map {}.", path);
        }
        else if (kind == Kind::Volume || kind == Kind::Rebake)
        {
#if defined(FOUNDATION_EDITOR_VOLUME_IMPORT)
            stage = "Baking density";
            LOG(Editor, LogInfo, "Baking density from {} (grid '{}', max resolution {})", path,
                options.grid.empty() ? "auto" : options.grid.c_str(), options.maxResolution);
            Asset::VolumeGridSelection selection;
            if (!Asset::ImportNanoVDB(path.c_str(), options, imported, error, &selection, &cancelled))
                return;
            data.Adopt(std::move(imported));
            // Density images have their own 3D handle table in Editor.
            data.textures.clear();
            for (auto& volume : data.volumes)
            {
                volume.source = path;
                volume.grids = selection.grids;
                volume.grid =
                    int(std::find(volume.grids.begin(), volume.grids.end(), selection.selected) - volume.grids.begin());
                volume.bakedGrid = selection.selected;
                volume.maxResolution = int(options.maxResolution);
            }
#else
            error = "This build does not include the NanoVDB importer.";
            return;
#endif
        }
        else
        {
            if (!Asset::ImportGltf(path.c_str(), imported, error, &cancelled, workers))
                return;
            data.Adopt(std::move(imported));
        }
        if (cancelled || !error.empty())
            return;
        if (kind != Kind::Environment && data.meshes.empty() && data.volumes.empty())
        {
            error = "The scene contains no supported geometry or volumes.";
            return;
        }
        auto texture = [&](String name, FTexture const& image)
        {
            LOG(Editor, LogInfo, "Preparing texture {} '{}' ({} x {} x {}, {} mips, {} bytes)", textures.size(),
                name, image.GetWidth(), image.GetHeight(), image.GetDepth(), image.GetNumMips(), image.bytes.size());
            textures.push_back({std::move(name), &image, SerializedFromTexture(image)});
        };
        for (auto const& src : data.textures)
            texture(src.name, *src.image);
        for (auto const& volume : data.volumes)
            texture(Format("{} / {}", data.nodes[volume.node].name, volume.bakedGrid), *volume.density);
        environmentStart = textures.size();
        if (data.environmentMap && kind != Kind::Append)
        {
            stage = "Filtering environment";
            LOG(Editor, LogInfo, "Filtering environment map ({} x {})", data.environmentMap->GetWidth(),
                data.environmentMap->GetHeight());
            PrepareEnvironmentMap(*data.environmentMap, lighting, workers, GLOBAL_ALLOC);
            texture("Environment marginal CDF", lighting.marginal);
            texture("Environment conditional CDF", lighting.conditional);
            texture("Environment specular", lighting.specular);
        }
        stage = "Preparing geometry";
        if (!data.meshes.empty())
            LOG(Editor, LogInfo, "Preparing {} geometry resources for {} mesh instances", data.meshes.size(),
                data.instances.size());
        bool firstClip = data.tracks.empty() && !data.clips.empty();
        data.Evaluate(firstClip ? data.clips.front().start : 0.f, firstClip ? 0 : -1);
        geometry.resize(data.meshes.size());
        Vector<uint8_t> failed(geometry.size(), 0, GLOBAL_ALLOC);
        Asset::ForEachImportItem(workers, "Prepare scene geometry", geometry.size(), &cancelled, [&](size_t i)
        {
            auto& src = data.meshes[i];
            auto& dst = geometry[i];
            auto const& name = data.nodes[src.node].name;
            auto const& source = *src.source;
            if (source.curve)
            {
                LOG(Editor, LogInfo, "Preparing curve geometry {} '{}' ({} leaves)", i, name,
                    source.curve->leaves.size());
                failed[i] = !Asset::PackCurve(*source.curve, dst.curve, dst.bytes);
                return;
            }
            LOG(Editor, LogInfo, "Preparing {}mesh {} '{}' ({} vertices, {} indices)", src.skin >= 0 ? "skinned " : "",
                i, name, source.vertices.size(), source.indices.size());
            if (src.skin >= 0)
                src.PackSkin(data.skins[src.skin], data.nodes);
            else if (meshShaders)
            {
                auto packed = Asset::PackMesh(source);
                dst.mesh = std::move(packed.first);
                dst.bytes = std::move(packed.second);
            }
            else
            {
                src.packed.resize(source.vertices.size());
                for (size_t v = 0; v < source.vertices.size(); ++v)
                    src.packed[v] = FQVertex::Pack(source.vertices[v]);
            }
        });
        if (cancelled)
            return;
        for (size_t i = 0; i < failed.size(); ++i)
        {
            if (failed[i])
            {
                error = Format("Could not prepare curves for {}.", data.nodes[data.meshes[i].node].name);
                return;
            }
        }
        stage = "Uploading resources";
    }

    String AssetLoad::ResourceName(size_t index) const
    {
        if (index < textures.size())
            return Format("texture {} '{}'", index, textures[index].name);
        auto i = index - textures.size();
        auto const& mesh = data.meshes[i];
        return Format("{} {} '{}'", mesh.source->curve ? "curve" : "mesh", i, data.nodes[mesh.node].name);
    }

    bool AssetLoad::NeedsMoreDescriptors(GPUScene& gpu) const
    {
        auto two = gpu.GetTexture2DPool()->GetStats();
        auto three = gpu.GetTexture3DPool()->GetStats();
        return two.activeBindings + textures.size() - data.volumes.size() > two.capacity ||
            three.activeBindings + data.volumes.size() > three.capacity;
    }

    bool AssetLoad::Submit(GPUScene& gpu)
    {
        if (!reserved)
        {
            auto grow = [&](BindlessPool* pool, size_t count)
            {
                if (count)
                    pool->ReserveAfterGPUCompletion(uint32_t(pool->GetStats().activeBindings + count));
            };
            size_t volumes = data.volumes.size();
            grow(gpu.GetTexture3DPool(), volumes);
            grow(gpu.GetTexture2DPool(), textures.size() - volumes);
            reserved = true;
        }
        size_t bytes = 0;
        size_t begin = submitted;
        while (submitted < Total() && submitted - begin < 16 && bytes < (32u << 20))
        {
            Result result;
            auto name = ResourceName(submitted);
            if (submitted < textures.size())
            {
                auto& t = textures[submitted];
                FBlobDeserializer reader(t.image->bytes);
                result = gpu.Upload(&reader, t.descriptor, t.handle, t.name.c_str());
                bytes += t.image->bytes.size();
            }
            else
            {
                size_t i = submitted - textures.size();
                auto& g = geometry[i];
                auto& mesh = data.meshes[i];
                FBlobDeserializer reader(g.bytes);
                if (mesh.source->curve)
                    result = gpu.Upload(&reader, g.curve, mesh.geometry);
                else if (!g.bytes.empty())
                    result = gpu.Upload(&reader, g.mesh, mesh.geometry);
                else
                    result = gpu.Allocate(uint32_t(mesh.source->vertices.size()), uint32_t(mesh.source->indices.size()),
                                          mesh.geometry, false,
                                          mesh.skin < 0 ? GPUScene::GeometryHistory::None
                                                        : GPUScene::GeometryHistory::KeepPositionHistory);
                bytes += g.bytes.size() + mesh.packed.size() * sizeof(FQVertex);
            }
            if (result != Result::InProgress && result != Result::Ready)
            {
                error = Format("Could not upload {} from {} (GPUScene result {}).", name, path, int(result));
                return false;
            }
            LOG(Editor, LogInfo, "Submitted {} to GPUScene ({}/{})", name, submitted + 1, Total());
            ++submitted;
        }
        return true;
    }

    void AssetLoad::Discard(GPUScene& gpu)
    {
        Vector<GeometryHandle> geometryHandles(GLOBAL_ALLOC);
        Vector<TextureHandle> textureHandles(GLOBAL_ALLOC);
        for (auto& mesh : data.meshes)
            if (mesh.geometry.IsValid())
                geometryHandles.push_back(mesh.geometry);
        for (auto& texture : textures)
            if (texture.handle.IsValid())
                textureHandles.push_back(texture.handle);
        gpu.Retire(std::move(geometryHandles), std::move(textureHandles));
    }

    void Workspace::StartLoad(UniquePtr<AssetLoad> load)
    {
        load->firstLogLine = console.NextSequence();
        LOG(Editor, LogInfo, "Queued asset {}", load->path);
        for (auto& old : loads)
        {
            if (load->kind == Kind::Open ||
                (old->kind == load->kind &&
                 (load->kind == Kind::Environment ||
                  (load->kind == Kind::Rebake && old->targetNode == load->targetNode))))
                old->cancelled = true;
        }
        error.clear();
        loads.push_back(std::move(load));
        ScheduleImports();
    }

    void Workspace::ScheduleImports(bool frontSceneUnloaded)
    {
        bool meshShaders = device->GetCapabilities().meshShaders;
        for (auto& queued : loads)
        {
            if (queued->cancelled || queued->job.IsValid())
                continue;
            if (queued->kind == Kind::Open && !(frontSceneUnloaded && queued == loads.front()))
            {
                queued->stage = "Unloading current scene";
                break;
            }
            auto* incoming = queued.get();
            incoming->stage = "Reading asset";
            incoming->job = importJobs->CreateJob("Editor asset import",
                [incoming, meshShaders, workers = importWorkers.get()] { incoming->Prepare(meshShaders, workers); });
        }
    }

    void Workspace::Open(char const* path, FileEvent event)
    {
        if (!path || !*path)
            return;
        auto ext = std::strrchr(path, '.');
        if (ext && SDL_strcasecmp(ext, ".vdb") == 0)
        {
            error = "Convert the OpenVDB density grid to NanoVDB (.nvdb) to import it.";
            LOG(Editor, LogWarn, "Could not import {}. {}", path, error);
            return;
        }
        auto kind = Kind::Open;
        if (event == environmentPathEvent || (ext && SDL_strcasecmp(ext, ".hdr") == 0))
            kind = Kind::Environment;
        else if (event == importVolumeEvent ||
                 (ext && (!SDL_strcasecmp(ext, ".nvdb") || !SDL_strcasecmp(ext, ".nanovdb"))))
            kind = Kind::Volume;
        else if (event == appendSceneEvent)
            kind = Kind::Append;
        StartLoad(ConstructUnique<AssetLoad>(GLOBAL_ALLOC, kind, path));
    }

    void Workspace::RebakeVolume(SceneVolume& volume)
    {
        auto load = ConstructUnique<AssetLoad>(GLOBAL_ALLOC, Kind::Rebake, volume.source.c_str());
        load->document = documentGeneration;
        load->targetNode = volume.node;
        load->options = {.grid = volume.grids[volume.grid], .maxResolution = uint32_t(volume.maxResolution)};
        StartLoad(std::move(load));
    }

    void Workspace::AdvanceLoads()
    {
        if (scene && scene->gpu->Poll(0) != Result::Ready)
            return;
        if (loads.empty() || (viewCheckpoint && !viewRetirement->IsComplete(viewCheckpoint)))
            return;
        auto& load = *loads.front();
        if (!load.job.IsValid() && !load.cancelled)
        {
            if (load.kind == Kind::Open)
            {
                if (!viewCheckpoint)
                {
                    viewRetirement->BeginEpoch();
                    viewCheckpoint = viewRetirement->Checkpoint();
                    return;
                }
                UnloadScene();
                viewCheckpoint = 0;
            }
            ScheduleImports(true);
        }
        if (!load.job.IsDone())
            return;
        if (!scene)
            CreateEmptyScene();
        auto& gpu = *scene->gpu;
        // The previous bounded batch has retired. Query the actual resource results before publishing.
        while (load.ready < load.submitted)
        {
            size_t i = load.ready;
            auto status = i < load.textures.size() ? gpu.Query(load.textures[i].handle)
                                                   : gpu.Query(load.data.meshes[i - load.textures.size()].geometry);
            if (status != Result::Ready)
            {
                load.error = Format("Loading {} from {} failed (GPUScene result {}).", load.ResourceName(i), load.path,
                                    int(status));
                break;
            }
            ++load.ready;
            LOG(Editor, LogInfo, "GPUScene ready for {} ({}/{})", load.ResourceName(i), load.ready, load.Total());
        }
        if (load.cancelled || !load.error.empty())
        {
            if (!load.cancelled)
            {
                error = load.error;
                LOG(Editor, LogError, "Failed to load {}. {}", load.path, error);
            }
            else
            {
                LOG(Editor, LogInfo, "Cancelled loading {}", load.path);
            }
            load.Discard(gpu);
            viewCheckpoint = 0;
            loads.pop_front();
            return;
        }
        if (load.submitted < load.Total())
        {
            // Growing a bindless pool replaces the descriptor layout used by existing graphs.
            bool grow = !load.reserved && load.NeedsMoreDescriptors(gpu);
            if (grow && !viewCheckpoint)
            {
                viewRetirement->BeginEpoch();
                viewCheckpoint = viewRetirement->Checkpoint();
                return;
            }
            load.Submit(gpu);
            if (grow)
            {
                ConfigureViews(true);
                viewCheckpoint = 0;
            }
            return;
        }
        bool rebuildViews = load.kind == Kind::Open || load.kind == Kind::Append || load.kind == Kind::Volume ||
            load.kind == Kind::Primitive;
        if (rebuildViews && !viewCheckpoint)
        {
            viewRetirement->BeginEpoch();
            viewCheckpoint = viewRetirement->Checkpoint();
            load.stage = "Preparing viewports";
            return;
        }
        PublishLoad(load);
        viewCheckpoint = 0;
        loads.pop_front();
    }

    void Workspace::PublishLoad(AssetLoad& load)
    {
        auto& gpu = *scene->gpu;
        Vector<TextureHandle> oldTextures(GLOBAL_ALLOC);
        auto& data = load.data;
        if (load.kind == Kind::Rebake)
        {
            auto target = std::find_if(scene->volumes.begin(), scene->volumes.end(), [&](auto const& v)
                                       { return v.node == load.targetNode && v.source == load.path; });
            if (load.document != documentGeneration || target == scene->volumes.end())
            {
                load.Discard(gpu);
                return;
            }
            auto const& baked = data.volumes.front();
            oldTextures.push_back(target->texture);
            target->density = baked.density;
            target->medium.boundsMin = baked.medium.boundsMin;
            target->medium.boundsMax = baked.medium.boundsMax;
            target->medium.maxDensity = baked.medium.maxDensity;
            target->bakedGrid = baked.bakedGrid;
            target->texture = load.textures.front().handle;
            dirty = true;
        }
        else
        {
            if (load.environmentStart < load.textures.size())
            {
                for (auto h : environmentHandles)
                    if (h.IsValid())
                        oldTextures.push_back(h);
                for (size_t i = 0; i < environmentHandles.size(); ++i)
                    environmentHandles[i] = load.textures[load.environmentStart + i].handle;
                gpu.SetEnvironmentLighting(environmentHandles[0], environmentHandles[1], environmentHandles[2],
                                           load.lighting);
            }
            if (load.kind == Kind::Environment)
            {
                scene->environmentMap = std::move(data.environmentMap);
                scene->useEnvironmentMap = true;
                dirty = true;
            }
            else
            {
                bool append = load.kind != Kind::Open, primitive = load.kind == Kind::Primitive;
                int firstNode = append ? int(scene->nodes.size()) : 0;
                bool frameVolume = load.kind == Kind::Volume && scene->order.empty();
                size_t textureCount = data.textures.size();
                for (size_t i = 0; i < data.volumes.size(); ++i)
                    data.volumes[i].texture = load.textures[textureCount + i].handle;
                if (append)
                {
                    // The document or the clicked parent may have disappeared during generation/upload.
                    if ((primitive && load.document != documentGeneration) ||
                        !scene->Append(std::move(data), primitive ? load.targetNode : -1))
                    {
                        load.Discard(gpu);
                        return;
                    }
                }
                else
                    static_cast<SceneData&>(*scene) = std::move(data);
                for (size_t i = 0; i < textureCount; ++i)
                    scene->textureHandles.push_back(load.textures[i].handle);
                if (!primitive && scene->lights.empty())
                {
                    int node = int(scene->nodes.size());
                    scene->nodes.push_back(
                        {.name = "Key light",
                         .rest = {.rotation = glm::rotation(float3(0, 0, -1), normalize(float3(-.6f, -1, -.4f)))}});
                    scene->order.push_back(node);
                    scene->lights.push_back(
                        {node,
                         {.flags = kGSLightTypeDirectional | to_integer(GSLightFlagsBits::UseShadow),
                          .color = {1, .91f, .78f},
                          .power = 3}});
                }
                bool source = append ? solo : scene->tracks.empty() && !scene->clips.empty();
                float time = append ? (source ? clipTime : playhead) : (source ? scene->clips.front().start : 0.f);
                scene->Evaluate(time, source && !scene->clips.empty() ? (append ? clip : 0) : -1);
                scene->Commit();
                ConfigureViews(append);
                if (primitive || load.kind == Kind::Volume)
                {
                    SelectNode(firstNode, false);
                    if (frameVolume)
                        FrameSelected(true);
                }
            }
        }
        if (!oldTextures.empty())
            gpu.Retire(Vector<GeometryHandle>(GLOBAL_ALLOC), std::move(oldTextures));
        LOG(Editor, LogInfo, "Loaded {}", load.path);
    }

    void Workspace::DrawLoading()
    {
        if (loads.empty())
            return;
        auto& load = *loads.front();
        auto* vp = ImGui::GetMainViewport();
        bool centered = load.kind == Kind::Open || !scene || scene->order.empty() || viewCheckpoint;
        ImVec2 pos = centered
            ? vp->GetCenter()
            : ImVec2(vp->WorkPos.x + vp->WorkSize.x * .5f, vp->WorkPos.y + ImGui::GetFrameHeight() * 3);
        ImGui::SetNextWindowPos(pos, ImGuiCond_Always, {.5f, centered ? .5f : 0.f});
        ImGui::SetNextWindowSize({std::min(UI::Pixels(730), vp->WorkSize.x * .95f), 0}, ImGuiCond_Always);
        if (ImGui::Begin("Loading asset", nullptr,
                         ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDocking |
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove))
        {
            auto slash = load.path.find_last_of("/\\");
            ImGui::TextUnformatted(load.path.c_str() + (slash == String::npos ? 0 : slash + 1));
            ImGui::TextUnformatted(load.cancelled ? "Cancelling" : load.stage.load());
            if (load.job.IsDone() && load.Total())
            {
                String count = Format("{} / {} resources ready", load.ready, load.Total());
                ImGui::ProgressBar(float(load.ready) / float(load.Total()), {-1, 0}, count.c_str());
            }
            else
                ImGui::ProgressBar(-float(ImGui::GetTime()), {-1, 0}, "");
            ImGui::SeparatorText("Console");
            console.DrawSince(load.firstLogLine, std::min(ImGui::GetTextLineHeightWithSpacing() * 9, vp->WorkSize.y * .32f));
            if (!load.cancelled && ImGui::Button("Cancel"))
                load.cancelled = true;
        }
        ImGui::End();
    }
} // namespace Editor
