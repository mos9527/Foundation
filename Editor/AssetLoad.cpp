#include "Wave.hpp"
#include <Asset/Importer/Curve.hpp>
#include <Asset/Importer/Gltf.hpp>
#include <Asset/Importer/Mesh.hpp>
#include <Asset/Importer/Parallel.hpp>
#include <glm/gtx/quaternion.hpp>
#include "LightmapInspector.hpp"
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    using Result = GPUScene::Result;
    using Kind = AssetLoad::Kind;

    void Workspace::RequestPrimitive(PrimitiveType type)
    {
        static constexpr char const* names[] = {"Cube", "Plane", "UV Sphere", "Uniform Volume"};
        auto load = ConstructUnique<AssetLoad>(GLOBAL_ALLOC, Kind::Primitive, names[int(type)]);
        load->document = documentGeneration;
        load->targetNode = selection.PrimaryNode();
        if (load->targetNode >= 0) load->targetID = scene->nodes[load->targetNode].documentID;
        load->primitive = type;
        if (type == PrimitiveType::UVSphere)
            sphereDraft = std::move(load);
        else
            StartLoad(std::move(load));
    }

    void AssetLoad::Prepare(JobSystem* workers)
    {
        if (cancelled)
            return;
        LOG(Editor, LogInfo, "Reading asset {}", path);
        Asset::FImportedScene imported;
        bool catalog = kind == Kind::ProjectImport;
        if (copySource)
        {
            projectAsset.emplace();
            if (!library->Import(path.c_str(), *projectAsset, error)) return;
        }
        if (catalog && projectAsset->type == AssetType::Audio)
        {
            library->ValidateAudio(projectAsset->id, error);
            return;
        }
        if (catalog && projectAsset->type == AssetType::Script)
        {
            library->ValidateScript(projectAsset->id, error);
            return;
        }
        if (projectAsset && projectAsset->type == AssetType::Model)
        {
            const bool material = catalog && !modelPart.empty() && !bindClip;
            auto* selection = kind == Kind::Append || material ? &modelPart : nullptr;
            if (!library->Model(*projectAsset, data, workers, cancelled, error, catalog && modelPart.empty(), selection)) return;
            if (bindClip) return;
            if (material)
            {
                for (auto& t : data.textures)
                    if (!library->RefreshTexture(t, t.image->GetFormat() == RHIResourceFormat::R8G8B8A8Srgb, error))
                        return;
                return; // RestoreDocument uploads only resources missing in the destination.
            }
            foundationScene = true; // The template has local document IDs to remap on append.
        }
        else if (catalog && projectAsset->type == AssetType::Texture)
        {
            if (data.textures.empty())
                data.textures.push_back({.name = projectAsset->path, .assetID = projectAsset->id});
        }
        else if (kind == Kind::Primitive)
        {
            stage = "Generating primitive";
            GeneratePrimitive();
        }
        else if (kind == Kind::Environment || (catalog && projectAsset->type == AssetType::Environment))
        {
            if (projectAsset)
            {
                data.environmentMap = library->EnvironmentSource(*projectAsset, true);
                data.environmentAsset = projectAsset->id;
            }
            else
            {
                auto bytes = AssetBytes::Open(path);
                if (bytes)
                    data.environmentMap = Asset::DecodeEnvironmentMap(bytes.Bytes());
            }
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
        else if ((kind == Kind::Open || kind == Kind::Append) &&
                 (IsCookedScenePath(path.c_str()) || IsDocumentPath(path.c_str())))
        {
            foundationScene = true;
            if (kind == Kind::Open)
            {
                if (!LoadEditorProject(path.c_str(), data, error, library, workers, cancelled)) return;
            }
            else if (IsCookedScenePath(path.c_str()))
            {
                if (!LoadCookedScene(path.c_str(), data, error)) return;
            }
            else
            {
                SharedPtr<ProjectLibrary> opened;
                if (!LoadProjectDocument(path.c_str(), data, error, opened, workers, cancelled)) return;
                if (opened && !opened->ReadModules(data.modules, error)) return;
                for (auto& c : data.components)
                    if (c.type == "AudioPlayer")
                    {
                        auto* clip = AudioClipField(c);
                        if (clip && !clip->text.empty() && !library->Find(clip->text) &&
                            !EmbedAudio(c, opened.get(), error)) return;
                    }
                    else if (c.type == "LuaBehaviour" && !c.scriptAsset.empty() && !library->Find(c.scriptAsset))
                    {
                        if (!opened || !opened->ReadScript(c.scriptAsset, c.scriptName, c.scriptSource, error))
                            return;
                        c.scriptAsset.clear();
                    }
                for (auto& clip : data.clips)
                    if (!clip.assetID.empty() && !library->Find(clip.assetID))
                    {
                        if (!clip.issue.empty())
                        {
                            error = clip.issue;
                            return;
                        }
                        clip.assetID.clear();
                        clip.part.clear();
                        clip.targetRoot = 0;
                    }
                for (auto& m : data.meshes)
                    if (!library->Find(m.assetID))
                        m.assetID.clear();
                for (auto& t : data.textures)
                    if (!library->Find(t.assetID))
                        t.assetID.clear();
            }
        }
        else if (kind != Kind::Restore && kind != Kind::Lighting)
        {
            error = "Choose a project document or import this file through Assets.";
            return;
        }
        if (cancelled || !error.empty())
            return;
        if (kind == Kind::Append && library && !library->ImportEmbeddedAssets(data, error))
            return;
        if (!catalog && kind != Kind::Environment && kind != Kind::Restore && kind != Kind::Lighting &&
            !foundationScene && data.meshes.empty() && data.volumes.empty())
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
        uploadImages.resize(data.textures.size());
        Vector<String> textureErrors(data.textures.size(), GLOBAL_ALLOC);
        Asset::ForEachImportItem(workers, "Prepare material textures", data.textures.size(), &cancelled, [&](size_t i)
        {
            auto& src = data.textures[i];
            if (!library)
            {
                uploadImages[i] = src.image;
                return;
            }
            bool gamma = !src.image || src.image->GetFormat() == RHIResourceFormat::R8G8B8A8Srgb;
            auto& diagnostic = textureErrors[i];
            if (kind != Kind::Restore && !library->RefreshTexture(src, gamma, diagnostic, catalog)) return;
            uploadImages[i] = library->MaterialTexture(src, libraryJobs, &diagnostic);
            if (!uploadImages[i] && diagnostic.empty()) diagnostic = Format("Failed to cache texture {}.", src.name);
        });
        if (cancelled) return;
        for (size_t i = 0; i < uploadImages.size(); ++i)
        {
            if (!textureErrors[i].empty())
            {
                error = std::move(textureErrors[i]);
                return;
            }
            texture(data.textures[i].name, *uploadImages[i]);
        }
        for (auto const& volume : data.volumes)
            texture(Format("{} / {}", data.nodes[volume.node].name, volume.bakedGrid), *volume.density);
        environmentStart = textures.size();
        if (!catalog && data.environmentMap && kind != Kind::Append && !keepEnvironment)
        {
            stage = "Filtering environment";
            LOG(Editor, LogInfo, "Filtering environment map ({} x {})", data.environmentMap->GetWidth(),
                data.environmentMap->GetHeight());
            if (kind != Kind::Lighting && kind != Kind::Environment)
                sunSettings = data.SunSettings();
            if (interactive && kind == Kind::Open)
            {
                CameraSettings camera;
                GPUScene::TextureStreamingSettings streaming;
                camera.pipeline = rayQueries ? Pipeline::Progressive : Pipeline::Raster;
                if (!data.renderSettings.Empty())
                    data.renderSettings.Apply(camera, streaming, rayQueries, initialPipeline);
                else if (initialPipeline && rayQueries)
                    camera.pipeline = *initialPipeline;
                environmentProducts = {camera.pipeline != Pipeline::Raster, camera.pipeline == Pipeline::Raster};
            }
            if (library)
            {
                String diagnostic;
                if (!library->Environment(*data.environmentMap, lighting, workers, &diagnostic, sunSettings,
                                          environmentProducts) && !lighting.panorama.IsValid())
                {
                    error = diagnostic.empty() ? String("Cannot prepare environment lighting.") : diagnostic;
                    return;
                }
            }
            else
                PrepareEnvironmentMap(*data.environmentMap, lighting, workers, GLOBAL_ALLOC, sunSettings,
                                      environmentProducts);
            auto upload = [&](char const* name, FTexture const& image, TextureHandle previous)
            {
                if (image.IsValid() && !previous.IsValid())
                    texture(name, image);
            };
            upload("Environment marginal CDF", lighting.marginal, reuseEnvironment.marginal);
            upload("Environment conditional CDF", lighting.conditional, reuseEnvironment.conditional);
            upload("Environment panorama", lighting.panorama, reuseEnvironment.panorama);
            upload("Environment specular", lighting.specular, reuseEnvironment.specular);
            upload("Environment sky", lighting.sky, reuseEnvironment.sky);
        }
        if (kind == Kind::Lighting)
            return;
        stage = "Preparing geometry";
        if (!data.meshes.empty())
            LOG(Editor, LogInfo, "Preparing {} geometry resources for {} mesh instances", data.meshes.size(),
                data.instances.size());
        bool firstClip = !placement && data.AuditionOnOpen();
        data.Evaluate(firstClip ? data.clips.front().start : 0.f, firstClip ? 0 : -1);
        geometry.resize(data.meshes.size());
        Vector<String> failures(geometry.size(), GLOBAL_ALLOC);
        Asset::ForEachImportItem(workers, "Prepare scene geometry", geometry.size(), &cancelled, [&](size_t i)
        {
            auto& src = data.meshes[i];
            auto& dst = geometry[i];
            if (dst.retained)
                return;
            auto const& name = data.nodes[src.node].name;
            auto const& source = *src.source;
            if (library && !src.cooked && !src.Deformable())
            {
                String diagnostic;
                auto bytes = library->Geometry(source, {.rigid = true, .revision = src.geometryRevision}, &diagnostic, name);
                if (bytes.empty())
                {
                    failures[i] = std::move(diagnostic);
                    return;
                }
                DocumentIO::Reader reader{bytes.Bytes()};
                reader.backing = bytes;
                Asset::Mesh decoded;
                if (!ReadCookedGeometry(reader, decoded, src.cooked, true) || !reader.Done())
                {
                    failures[i] = "Invalid cooked geometry stream.";
                    return;
                }
            }
            if (src.cooked && !src.Deformable())
            {
                dst.upload = std::move(src.cooked);
                return;
            }
            if (source.curve)
            {
                LOG(Editor, LogInfo, "Preparing curve geometry {} '{}' ({} leaves)", i, name,
                    source.curve->leaves.size());
                auto upload = ConstructShared<CookedGeometry>(GLOBAL_ALLOC);
                if (!Asset::PackCurve(*source.curve, upload->curve, upload->bytes))
                    failures[i] = "Could not pack curve geometry.";
                dst.upload = std::move(upload);
                return;
            }
            LOG(Editor, LogInfo, "Preparing {}mesh {} '{}' ({} vertices, {} indices)", src.Deformable() ? "deformable " : "",
                i, name, source.vertices.size(), source.indices.size());
            if (src.Deformable())
                src.PackDeformed(data.skins, data.nodes);
            else
            {
                auto packed = Asset::PackMesh(source);
                auto upload = ConstructShared<CookedGeometry>(GLOBAL_ALLOC);
                upload->mesh = std::move(packed.first);
                upload->bytes = std::move(packed.second);
                dst.upload = std::move(upload);
            }
        });
        if (cancelled)
            return;
        for (size_t i = 0; i < failures.size(); ++i)
        {
            if (!failures[i].empty())
            {
                error = Format("Could not prepare geometry for '{}'. {}", data.nodes[data.meshes[i].node].name,
                               failures[i]);
                return;
            }
        }
        if (placement)
        {
            placementRoot = data.PlaceAt(*placement);
            if (placementRoot < 0)
            {
                error = "The selected scene has no objects to place.";
                return;
            }
        }
        if ((kind == Kind::Open || kind == Kind::Restore || (kind == Kind::Append && foundationScene)) &&
            data.lightmap.field)
        {
            stage = "Preparing lightmap";
            PrepareLoadedLightmap(*this, workers);
            if (cancelled || !error.empty())
                return;
        }
        stage = "Uploading resources";
        if (catalog)
        {
            geometry.clear();
            lightmapGeometry.clear();
            if (projectAsset->type != AssetType::Texture || !data.textures.front().documentID)
                textures.clear(); // Catalog-only assets do not acquire GPU residency.
        }
    }

    String AssetLoad::ResourceName(size_t index) const
    {
        if (index < textures.size())
            return Format("texture {} '{}'", index, textures[index].name);
        auto i = index - textures.size();
        if (i < geometry.size())
        {
            auto const& mesh = data.meshes[i];
            return Format("{} {} '{}'", mesh.source->curve ? "curve" : "mesh", i, data.nodes[mesh.node].name);
        }
        return Format("lightmap mesh {}", i - geometry.size());
    }

    Tuple<uint32_t, uint32_t, uint32_t> AssetLoad::DescriptorCounts(Scene& scene) const
    {
        auto& gpu = *scene.gpu;
        auto streaming = gpu.GetTextureStreamingStats();
        uint32_t images = gpu.GetTexture2DPool()->GetStats().activeBindings + streaming.tailsOnly;
        uint32_t volumes = scene.Required3DBindings();
        uint32_t cubes = scene.RequiredCubeBindings();
        bool canStream = streaming.textures != 0;
        for (size_t i = 0; i < textures.size(); ++i)
        {
            if (i < retainedTextures.size() && retainedTextures[i].IsValid()) continue;
            auto const& desc = textures[i].descriptor;
            auto const viewDim = desc.GetViewDimension();
            if (viewDim == RHITextureDimension::E3D) ++volumes;
            else if (viewDim == RHITextureDimension::ECube) ++cubes;
            else ++images;
            if (i < data.textures.size() && desc.GetNumMips() > 1 && std::max(desc.GetWidth(), desc.GetHeight()) > GPUScene::kMaterialMipTailExtent)
            {
                ++images; // Each streamed logical tail can also own one detailed physical image.
                canStream = true;
            }
        }
        for (auto const& c : data.components)
            if (c.type == "ReflectionProbe" && c.reflection.capture)
                ++cubes;
        return {images + uint32_t(canStream), volumes, cubes}; // One replacement upload may be in flight.
    }

    bool AssetLoad::NeedsMoreDescriptors(Scene& scene) const
    {
        auto& gpu = *scene.gpu;
        auto [images, volumes, cubes] = DescriptorCounts(scene);
        return images > gpu.GetTexture2DPool()->GetStats().capacity ||
            volumes > gpu.GetTexture3DPool()->GetStats().capacity ||
            cubes > gpu.GetTextureCubePool()->GetStats().capacity;
    }

    bool AssetLoad::Submit(Scene& scene)
    {
        auto& gpu = *scene.gpu;
        if (!reserved)
        {
            auto [images, volumes, cubes] = DescriptorCounts(scene);
            gpu.GetTexture2DPool()->ReserveAfterGPUCompletion(images);
            gpu.GetTexture3DPool()->ReserveAfterGPUCompletion(volumes);
            gpu.GetTextureCubePool()->ReserveAfterGPUCompletion(cubes);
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
                auto reader = t.image->BlobReader();
                if (submitted < retainedTextures.size() && retainedTextures[submitted].IsValid())
                {
                    t.handle = retainedTextures[submitted];
                    result = Result::Ready;
                }
                else
                {
                    result = submitted < data.textures.size()
                        ? gpu.UploadMaterialTexture(reader, t.descriptor, t.handle, t.name.c_str(),
                                                    data.textures[submitted].opaqueAlpha)
                        : gpu.Upload(&reader, t.descriptor, t.handle, t.name.c_str());
                    bytes += t.image->bytes.size();
                }
            }
            else if (submitted < textures.size() + geometry.size())
            {
                size_t i = submitted - textures.size();
                auto& g = geometry[i];
                auto& mesh = data.meshes[i];
                if (g.retained)
                    result = Result::Ready;
                else if (g.upload)
                {
                    auto reader = g.upload->BlobReader();
                    result = mesh.source->curve ? gpu.Upload(&reader, g.upload->curve, mesh.geometry)
                                                : gpu.Upload(&reader, g.upload->mesh, mesh.geometry);
                    bytes += g.upload->Payload().size();
                }
                else
                    result = gpu.Allocate(uint32_t(mesh.source->vertices.size()), uint32_t(mesh.source->indices.size()),
                                          mesh.geometry, false, GPUScene::GeometryHistory::KeepPositionHistory);
                bytes += mesh.packed.size() * sizeof(FDynamicVertex);
            }
            else
            {
                auto& lg = lightmapGeometry[submitted - textures.size() - geometry.size()];
                if (lg.retained)
                    result = Result::Ready;
                else
                {
                    auto reader = lg.upload->BlobReader();
                    result = gpu.Upload(&reader, lg.upload->mesh, lg.handle, GPUScene::MeshUsage::RasterOnly);
                    bytes += lg.upload->Payload().size();
                }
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

    void AssetLoad::CheckUploads(GPUScene& gpu)
    {
        // The previous bounded batch has retired. Query the actual resource results before publishing.
        while (ready < submitted)
        {
            size_t i = ready;
            auto status = i < textures.size() ? gpu.Query(textures[i].handle)
                : i < textures.size() + geometry.size()
                ? gpu.Query(data.meshes[i - textures.size()].geometry)
                : gpu.Query(lightmapGeometry[i - textures.size() - geometry.size()].handle);
            if (status != Result::Ready)
            {
                error = Format("Loading {} from {} failed (GPUScene result {}).", ResourceName(i), path, int(status));
                break;
            }
            ++ready;
            LOG(Editor, LogInfo, "GPUScene ready for {} ({}/{})", ResourceName(i), ready, Total());
        }
    }

    void AssetLoad::Discard(GPUScene& gpu)
    {
        Vector<GeometryHandle> geometryHandles(GLOBAL_ALLOC);
        Vector<TextureHandle> textureHandles(GLOBAL_ALLOC);
        for (size_t i = 0; i < data.meshes.size(); ++i)
            if (data.meshes[i].geometry.IsValid() && (i >= geometry.size() || !geometry[i].retained))
                geometryHandles.push_back(data.meshes[i].geometry);
        for (auto const& lg : lightmapGeometry)
            if (lg.handle.IsValid() && !lg.retained)
                geometryHandles.push_back(lg.handle);
        for (size_t i = 0; i < textures.size(); ++i)
            if (textures[i].handle.IsValid() && (i >= retainedTextures.size() || !retainedTextures[i].IsValid()))
                textureHandles.push_back(textures[i].handle);
        gpu.Retire(std::move(geometryHandles), std::move(textureHandles));
    }

    EnvironmentHandles AssetLoad::PublishEnvironment(Scene& scene) const
    {
        EnvironmentHandles h = reuseEnvironment;
        for (size_t i = environmentStart; i < textures.size(); ++i)
        {
            auto const& t = textures[i];
            if (t.image == &lighting.marginal) h.marginal = t.handle;
            if (t.image == &lighting.conditional) h.conditional = t.handle;
            if (t.image == &lighting.panorama) h.panorama = t.handle;
            if (t.image == &lighting.specular) h.specular = t.handle;
            if (t.image == &lighting.sky) h.sky = t.handle;
        }
        scene.gpu->SetEnvironmentLighting(h.marginal, h.conditional, h.panorama, h.specular, lighting, h.sky);
        scene.environmentSun = lighting.sun;
        scene.environmentRadianceScale = lighting.radianceScale;
        scene.publishedSunSettings = sunSettings;
        return h;
    }

    // Called after drawing the views. A split layout may need both products at the same time.
    bool Workspace::PrepareViewLighting()
    {
        if (!scene->environmentMap || !scene->useEnvironmentMap)
            return false;
        bool arc = scene->probes.field && scene->probes.field->AzimuthSun() &&
                   (showProbeBounds || showProbeSpheres || showProbeBricks || showProbeOccupancy);
        bool sampling = false, raster = environmentPreview || arc || BakeModeLocked();
        auto require = [&](CameraView const& v)
        {
            sampling |= v.pipeline != Pipeline::Raster;
            raster |= v.pipeline == Pipeline::Raster;
        };
        for (auto const& [id, v] : views)
            if (v.visible) require(v);
        if (game && game->view.visible) require(game->view);
        if (still) require(*still);

        auto sun = scene->SunSettings();
        bool changed = environmentHandles.specular.IsValid() && sun != scene->publishedSunSettings;
        bool missing = (sampling && !environmentHandles.marginal.IsValid()) ||
                       (raster && !environmentHandles.specular.IsValid());
        if (!changed && !missing)
        {
            environmentFailed = false;
            return false;
        }
        // Keep the previous sky during a slider gesture. A bake owns its tables until it completes.
        if (editFields || !loads.empty() || probeBake.Active() || environmentFailed ||
            (lightmapJob && environmentHandles.specular.IsValid() && !changed))
            return false;
        auto load = ConstructUnique<AssetLoad>(GLOBAL_ALLOC, Kind::Lighting, "Environment lighting");
        load->data.environmentMap = scene->environmentMap;
        load->sunSettings = sun;
        load->environmentProducts = {sampling || environmentHandles.marginal.IsValid(),
                                     raster || environmentHandles.specular.IsValid()};
        load->reuseEnvironment = environmentHandles;
        if (changed)
        {
            load->reuseEnvironment.specular = {};
            load->reuseEnvironment.sky = {};
        }
        StartLoad(std::move(load));
        return true;
    }

    void Workspace::StartLoad(UniquePtr<AssetLoad> load)
    {
        load->libraryJobs = libraryJobs.get();
        load->interactive = true;
        load->rayQueries = device->GetCapabilities().raytracingInline;
        load->initialPipeline = launchPipeline;
        if (scene && (load->kind == Kind::Environment || load->kind == Kind::Restore))
        {
            if (load->kind == Kind::Environment)
                load->sunSettings = scene->SunSettings();
            auto pipeline = views.at(focused).pipeline;
            load->environmentProducts = {pipeline != Pipeline::Raster, pipeline == Pipeline::Raster};
        }
        if (load->kind != Kind::Open)
            load->library = library;
        if (load->kind == Kind::Open && scene)
            FinishEdit();
        load->firstLogLine = console.NextSequence();
        LOG(Editor, LogInfo, "Queued asset {}", load->path);
        load->document = documentGeneration;
        for (auto& old : loads)
        {
            if (old->kind == Kind::Open && !old->cancelled)
                load->document = old->document;
            if (load->kind == Kind::Open ||
                (old->kind == load->kind &&
                 (load->kind == Kind::Environment ||
                  (load->kind == Kind::Rebake && old->targetNode == load->targetNode))))
                old->cancelled = true;
        }
        if (load->kind == Kind::Open)
            load->document = documentGeneration + 1;
        error.clear();
        // Resolve the history cursor before publishing independent queued edits.
        if (load->kind == Kind::Restore)
            loads.push_front(std::move(load));
        else
            loads.push_back(std::move(load));
        ScheduleImports();
    }

    void Workspace::ScheduleImports(bool frontSceneUnloaded)
    {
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
                [incoming, workers = importWorkers.get()] { incoming->Prepare(workers); });
        }
    }

    void Workspace::OpenProject(char const* path, bool interactive)
    {
        String document;
        switch (ResolveProject(path, document, error))
        {
        case ProjectChoice::ChooseDocument:
            if (interactive)
                RequestOpen(window, openSceneEvent, path);
            else
                error = "The project folder contains multiple documents. Specify a .fndoc file.";
            return;
        case ProjectChoice::Failed:
            LOG(Editor, LogError, "{}", error);
            return;
        case ProjectChoice::Ready:
            StopPlay();
            StartLoad(ConstructUnique<AssetLoad>(GLOBAL_ALLOC, Kind::Open, document.c_str()));
            return;
        }
    }

    void Workspace::ImportPath(char const* path)
    {
        if (!path || !*path)
            return;
        std::error_code ec;
        if (IsDocumentPath(path) || std::filesystem::is_directory(std::filesystem::u8path(path), ec))
        {
            OpenProject(path);
            return;
        }
        StopPlay();
        if (!DocumentReady())
        {
            pendingImports.emplace_back(path);
            return;
        }
        auto* ext = std::strrchr(path, '.');
        if (IsCookedScenePath(path))
            Open(path, appendSceneEvent);
        else if (ext && (!SDL_strcasecmp(ext, ".nvdb") || !SDL_strcasecmp(ext, ".nanovdb") || !SDL_strcasecmp(ext, ".vdb")))
            Open(path, importVolumeEvent);
        else
            RequestAsset(path, true);
    }

    void Workspace::Open(char const* path, FileEvent event)
    {
        if (!path || !*path)
            return;
        if (event == openSceneEvent)
        {
            OpenProject(path);
            return;
        }
        StopPlay();
        if (!DocumentReady())
            return;
        auto ext = std::strrchr(path, '.');
        if (event == openScriptEvent)
        {
            LoadScript(path);
            return;
        }
        if (ext && SDL_strcasecmp(ext, ".vdb") == 0)
        {
            error = "Convert the OpenVDB density grid to NanoVDB (.nvdb) to import it.";
            LOG(Editor, LogWarn, "Could not import {}. {}", path, error);
            return;
        }
        auto kind = Kind::Append;
        if (event == environmentPathEvent || (ext && SDL_strcasecmp(ext, ".hdr") == 0))
            kind = Kind::Environment;
        else if (event == importVolumeEvent ||
                 (ext && (!SDL_strcasecmp(ext, ".nvdb") || !SDL_strcasecmp(ext, ".nanovdb"))))
            kind = Kind::Volume;
        auto load = ConstructUnique<AssetLoad>(GLOBAL_ALLOC, kind, path);
        if (kind == Kind::Append || kind == Kind::Environment)
            load->projectAsset = library->At(std::filesystem::u8path(path));
        if (kind == Kind::Append && !IsDocumentPath(path) && !IsCookedScenePath(path))
            load->copySource = !load->projectAsset;
        StartLoad(std::move(load));
    }

    void Workspace::RebakeVolume(SceneVolume& volume)
    {
        auto load = ConstructUnique<AssetLoad>(GLOBAL_ALLOC, Kind::Rebake, volume.source.c_str());
        load->document = documentGeneration;
        load->targetNode = volume.node;
        load->targetID = volume.documentID;
        load->previousDensity = volume.density;
        load->options = {.grid = volume.grids[volume.grid], .maxResolution = uint32_t(volume.maxResolution)};
        StartLoad(std::move(load));
    }

    void Workspace::CheckLoadTargets(SceneData const& destination)
    {
        auto valid = [&](AssetLoad const& load)
        {
            if (load.kind == Kind::Primitive && load.targetNode >= 0)
                return size_t(load.targetNode) < destination.nodes.size() &&
                    destination.nodes[load.targetNode].documentID == load.targetID &&
                    std::find(destination.order.begin(), destination.order.end(), load.targetNode) !=
                    destination.order.end();
            if (load.kind == Kind::Rebake)
                return std::any_of(destination.volumes.begin(), destination.volumes.end(),
                                   [&](auto const& v)
                                   {
                                       return v.documentID == load.targetID && v.density == load.previousDensity &&
                                           v.maxResolution == int(load.options.maxResolution) &&
                                           (v.grids.empty() || v.grids[v.grid] == load.options.grid);
                                   });
            return true;
        };
        for (auto& load : loads)
            if (!valid(*load))
                load->cancelled = true;
        if (sphereDraft && !valid(*sphereDraft))
            sphereDraft.reset();
    }

    void Workspace::AdvanceLoads()
    {
        if (editFields && !loads.empty())
            return;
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
        load.CheckUploads(gpu);
        if (load.document != documentGeneration && load.kind != Kind::Open)
            load.cancelled = true;
        // A newer gesture or a history restore can supersede a filter job while the
        // previous sky is still displayed. Never republish retired handles.
        if (load.kind == Kind::Lighting && !load.cancelled &&
            (load.data.environmentMap != scene->environmentMap || load.sunSettings != scene->SunSettings() ||
             load.reuseEnvironment.panorama.index != environmentHandles.panorama.index ||
             load.reuseEnvironment.panorama.version != environmentHandles.panorama.version))
        {
            load.Discard(gpu);
            viewCheckpoint = 0;
            loads.pop_front();
            return;
        }
        if (load.cancelled || !load.error.empty())
        {
            if (load.kind == Kind::Lighting)
            {
                environmentFailed = true;
                requestProbeBake = false;
                reflectionBakeTarget = 0;
                bakingProbes.reset();
                CancelLightmap();
                jobTimer.Pause();
            }
            if (load.projectAsset && load.library)
                load.library->SetStatus(load.projectAsset->id, load.cancelled ? "Cancelled" : "Import failed");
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
            bool grow = !load.reserved && load.NeedsMoreDescriptors(*scene);
            if (grow && !viewCheckpoint)
            {
                viewRetirement->BeginEpoch();
                viewCheckpoint = viewRetirement->Checkpoint();
                return;
            }
            load.Submit(*scene);
            if (grow)
            {
                ConfigureViews(true);
                viewCheckpoint = 0;
            }
            return;
        }
        bool rebuildViews = load.kind == Kind::Open || load.kind == Kind::Append || load.kind == Kind::Volume ||
            load.kind == Kind::Primitive || load.kind == Kind::Restore;
        if (rebuildViews && !viewCheckpoint)
        {
            viewRetirement->BeginEpoch();
            viewCheckpoint = viewRetirement->Checkpoint();
            load.stage = "Preparing viewports";
            return;
        }
        auto completed = std::move(loads.front());
        loads.pop_front();
        viewCheckpoint = 0;
        PublishLoad(*completed);
    }

    void Workspace::PublishLoad(AssetLoad& load)
    {
        auto& gpu = *scene->gpu;
        Vector<TextureHandle> oldTextures(GLOBAL_ALLOC);
        Vector<GeometryHandle> oldGeometry(GLOBAL_ALLOC);
        auto& data = load.data;
        if (load.kind == Kind::ProjectImport)
        {
            auto const& asset = *load.projectAsset;
            if (asset.type == AssetType::Texture)
            {
                for (size_t i = 0; i < load.textures.size(); ++i)
                {
                    auto& row = data.textures[i];
                    auto it = std::ranges::find(scene->textures, row.documentID, &SceneTexture::documentID);
                    if (it == scene->textures.end() || it->assetID != asset.id)
                        oldTextures.push_back(load.textures[i].handle);
                    else
                    {
                        oldTextures.push_back(std::exchange(scene->textureHandles[it - scene->textures.begin()], load.textures[i].handle));
                        it->image = std::move(row.image);
                        it->sourceRevision = std::move(row.sourceRevision);
                        it->opaqueAlpha = row.opaqueAlpha;
                    }
                }
                if (!load.textures.empty())
                {
                    scene->Commit();
                    history.Commit(*scene, "Reimport Texture", Fields(Section::Textures));
                    dirty = true;
                    gpu.Retire(std::move(oldGeometry), std::move(oldTextures));
                }
            }
            else if (asset.type == AssetType::Model)
            {
                // Apply resource changes to the current document, including edits made during import.
                FinishEdit();
                if (load.bindClip)
                {
                    if (load.drop.track)
                    {
                        if (ProjectLibrary::DropClip(*scene, data, load.modelPart, load.drop, history, error) &&
                            timelinePlayer == load.drop.player)
                        {
                            auto it = std::ranges::find(scene->tracks, load.drop.track, &Track::documentID);
                            track = int(it - scene->tracks.begin());
                            strip = int(it->strips.size()) - 1;
                            Inspect(PropertiesTab::Animation);
                        }
                        return;
                    }
                    if (!ProjectLibrary::BindClip(*scene, data, load.modelPart, load.targetID, load.relinkClip, error))
                        return;
                    history.Commit(*scene, load.relinkClip ? "Relink Animation Clip" : "Bind Animation Clip",
                                   Fields(Section::Clips) | Fields(Section::Components) | Fields(Section::Skins));
                    dirty = true;
                    return;
                }
                SceneData current;
                if (!DecodeDocument(history.Current(), current))
                    return;
                if (!load.modelPart.empty())
                {
                    if (!ProjectLibrary::AssignMaterial(current, load.targetID, data, history))
                    {
                        error = "The target material slot is no longer available.";
                        return;
                    }
                    DocumentImage image;
                    uint64_t next = 1;
                    CaptureDocument(current, next, image, allFields);
                    RestoreDocument(image, 0, "Assign Material Copy");
                    return;
                }
                bool changed = ProjectLibrary::UpdateModel(current, data, asset.id);
                for (auto& binding : current.clips)
                    for (auto& channel : binding.channels)
                        if (!channel.documentID)
                            channel.documentID = history.AllocateID();
                for (auto& t : current.textures)
                {
                    if (t.assetID.empty())
                        continue;
                    auto found = std::ranges::find_if(data.textures,
                                                      [&](auto const& fresh)
                                                      {
                                                          return fresh.assetID == t.assetID && fresh.part == t.part &&
                                                              fresh.image->GetFormat() == t.image->GetFormat();
                                                      });
                    if (found == data.textures.end() && t.assetID == asset.id && !t.part.empty())
                    {
                        LOG(Editor, LogWarn, "Image {} is missing or ambiguous after reimport. Keeping an embedded copy.", t.part);
                        t.assetID.clear();
                        t.part.clear();
                        changed = true;
                    }
                    if (found != data.textures.end() && found->sourceRevision != t.sourceRevision)
                    {
                        t.sourceRevision = found->sourceRevision;
                        t.image = found->image;
                        t.opaqueAlpha = found->opaqueAlpha;
                        changed = true;
                    }
                }
                if (changed)
                {
                    DocumentImage image;
                    uint64_t next = 1;
                    CaptureDocument(current, next, image, allFields);
                    RestoreDocument(image, 0, "Reimport Model");
                }
                library->SetStatus(asset.id, "Imported");
            }
            else
                library->SetStatus(asset.id, "Imported");
            if (selectedAsset != asset.id || load.copySource)
                selectedPart.clear();
            selectedAsset = asset.id;
            if (load.copySource)
            {
                assetSearch[0] = 0;
                assetFilter = 0;
                shownAssets.reset();
                revealImport = true;
                Inspect(PropertiesTab::Asset);
            }
            return;
        }
        if (load.kind == Kind::Rebake)
        {
            auto target = std::find_if(scene->volumes.begin(), scene->volumes.end(),
                                       [&](auto const& v)
                                       {
                                           return v.documentID == load.targetID && v.node == load.targetNode &&
                                               v.density == load.previousDensity && v.source == load.path &&
                                               v.maxResolution == int(load.options.maxResolution) &&
                                               (v.grids.empty() || v.grids[v.grid] == load.options.grid);
                                       });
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
            if ((load.kind == Kind::Restore && !load.keepEnvironment) || load.environmentStart < load.textures.size())
            {
                auto old = environmentHandles;
                environmentHandles = load.PublishEnvironment(*scene);
                environmentFailed = false;
                auto retire = [&](TextureHandle h, TextureHandle kept)
                {
                    if (h.IsValid() && !kept.IsValid()) oldTextures.push_back(h);
                };
                retire(old.marginal, load.reuseEnvironment.marginal);
                retire(old.conditional, load.reuseEnvironment.conditional);
                retire(old.panorama, load.reuseEnvironment.panorama);
                retire(old.specular, load.reuseEnvironment.specular);
                retire(old.sky, load.reuseEnvironment.sky);
            }
            if (load.kind == Kind::Lighting)
            {
                if (!oldTextures.empty()) gpu.Retire(std::move(oldGeometry), std::move(oldTextures));
                dirty = true;
                for (auto& [id, v] : views) v.reset = true;
                if (game)
                {
                    game->session.needsPublish = true;
                    game->view.reset = true;
                }
                if (still) still->reset = true;
                return;
            }
            if (load.kind == Kind::Environment)
            {
                scene->environmentMap = std::move(data.environmentMap);
                scene->environmentAsset = std::move(data.environmentAsset);
                scene->useEnvironmentMap = true;
                dirty = true;
            }
            else
            {
                bool restore = load.kind == Kind::Restore;
                bool append = load.kind != Kind::Open && !restore, primitive = load.kind == Kind::Primitive;
                int firstNode = append ? int(scene->nodes.size()) : 0;
                bool frameVolume = load.kind == Kind::Volume && scene->order.empty();
                size_t textureCount = data.textures.size();
                for (size_t i = 0; i < data.volumes.size(); ++i)
                    data.volumes[i].texture = load.textures[textureCount + i].handle;
                if (restore)
                {
                    HashSet<uint32_t> geometry(GLOBAL_ALLOC), two(GLOBAL_ALLOC), three(GLOBAL_ALLOC);
                    for (auto& mesh : data.meshes)
                        geometry.insert(mesh.geometry.index);
                    for (size_t i = 0; i < textureCount; ++i)
                        two.insert(load.textures[i].handle.index);
                    for (auto& v : data.volumes)
                        three.insert(v.texture.index);
                    for (auto& mesh : scene->meshes)
                        if (!geometry.contains(mesh.geometry.index))
                            oldGeometry.push_back(mesh.geometry);
                    for (auto handle : scene->textureHandles)
                        if (!two.contains(handle.index))
                            oldTextures.push_back(handle);
                    for (auto& v : scene->volumes)
                        if (!three.contains(v.texture.index))
                            oldTextures.push_back(v.texture);
                    scene->textureHandles.clear();
                    InstallDocument(std::move(data));
                }
                else if (append)
                {
                    if (load.foundationScene)
                        history.RemapForAppend(data);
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
                for (auto const& lg : load.lightmapGeometry)
                    scene->lightmapMeshes[lg.original] = {lg.cooked, lg.handle};
                if (load.lightmapData && scene->lightmap.field)
                    stagedLightmapData = {scene->lightmap.field, std::move(load.lightmapData)};
                if (!restore && !load.foundationScene && !primitive && scene->lights.empty() && !scene->environmentMap)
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
                bool source = append || restore ? solo : scene->AuditionOnOpen();
                float time =
                    append || restore ? (source ? clipTime : playhead) : (source ? scene->clips.front().start : 0.f);
                if (!append && !restore) previewPlayers.clocks.clear();
                previewPlayers.Sync(*scene, true);
                scripts.Evaluate(*scene, time, source && !scene->clips.empty() ? (append || restore ? clip : 0) : -1, &previewPlayers);
                scene->Commit();
                ConfigureViews(append || restore);
                if (load.placement)
                    SelectNode(firstNode + load.placementRoot);
                else if (primitive || load.kind == Kind::Volume)
                {
                    SelectNode(firstNode);
                    if (frameVolume)
                        FrameSelected(true);
                }
            }
        }
        if (!oldGeometry.empty() || !oldTextures.empty())
            gpu.Retire(std::move(oldGeometry), std::move(oldTextures));
        if (load.kind == Kind::Open)
        {
            library = load.library;
            selectedAsset.clear();
            selectedPart.clear();
            expandedAssets.clear();
            shownAssets.reset();
            revealImport = false;
            ResetDocument(load.path.c_str());
            auto const& view = views.at(focused);
            if (!device->GetCapabilities().raytracingInline &&
                launchPipeline.value_or(view.documentPipeline.value_or(view.pipeline)) != Pipeline::Raster)
                LOG(Editor, LogWarn, "The requested path tracer requires ray queries. Using rasterization.");
            launchPipeline.reset();
            LOG(Editor, LogInfo, "Opened {} with {}", documentPath, pipelineNames[int(view.pipeline)]);
        }
        else if (load.kind == Kind::Restore)
        {
            if (load.historyDirection)
                history.Accept(load.historyDirection > 0);
            else if (!load.restoreLabel.empty())
                history.Commit(*scene, std::move(load.restoreLabel), allFields);
        }
        else
        {
            auto label = load.placement ? "Place Asset"
                : load.kind == Kind::Environment ? "Replace Environment"
                : load.kind == Kind::Rebake             ? "Rebake Volume"
                : load.kind == Kind::Volume             ? "Import Volume"
                : load.kind == Kind::Primitive          ? "Add Primitive"
                                                        : "Append Scene";
            auto fields = load.kind == Kind::Environment ? Fields(Section::Settings)
                : load.kind == Kind::Rebake              ? Fields(Section::Volumes)
                                                        : allFields;
            history.Commit(*scene, label, fields);
        }
        LOG(Editor, LogInfo, "Loaded {} ({} streamed material textures in scene)", load.path,
            gpu.GetTextureStreamingStats().textures);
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
