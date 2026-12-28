#include <RHIVulkan/Application.hpp>
#include <RenderCore/PipelineCache.hpp>
#include <thread>
#include "AssetLoad.hpp"
#include "SceneJob.hpp"
#include "View.hpp"

namespace Editor
{
    namespace
    {
        // Use the editor's restore path on an unpublished copy. Only bake products
        // go back into the document, never handles owned by this temporary device.
        bool Upload(Scene& scene, SceneData const& source, SharedPtr<ProjectLibrary> const& library,
                    JobSystem* jobs, String& error)
        {
            AssetLoad load(AssetLoad::Kind::Restore, source.name.c_str());
            load.library = library;
            load.data = source;
            load.Prepare(jobs);
            auto& gpu = *scene.gpu;
            while (load.error.empty() && load.submitted < load.Total())
            {
                load.Submit(scene);
                gpu.Join();
                load.CheckUploads(gpu);
            }
            if (!load.error.empty())
            {
                error = std::move(load.error);
                return false;
            }
            for (size_t i = 0; i < load.data.textures.size(); ++i)
                scene.textureHandles.push_back(load.textures[i].handle);
            for (size_t i = 0; i < load.data.volumes.size(); ++i)
                load.data.volumes[i].texture = load.textures[load.data.textures.size() + i].handle;
            if (load.environmentStart < load.textures.size())
            {
                auto* env = &load.textures[load.environmentStart];
                gpu.SetEnvironmentLighting(env[0].handle, env[1].handle, env[2].handle, env[3].handle, load.lighting);
            }
            static_cast<SceneData&>(scene) = std::move(load.data);
            CameraSettings camera;
            if (!scene.renderSettings.Empty())
                scene.renderSettings.Apply(camera, gpu.textureStreaming);
            return true;
        }
    } // namespace

    bool RunOffline(SceneData& data, SharedPtr<ProjectLibrary> const& library, BakeTargets targets,
                    SceneCapture const& capture, String& error)
    {
        VulkanApplication app(GLOBAL_ALLOC, true, "Foundation scene job");
        auto adapters = app.EnumerateDevices();
        if (adapters.empty())
        {
            error = "Offline rendering requires a Vulkan device.";
            return false;
        }
        auto discrete = std::ranges::find(adapters, RHIDeviceType::Discrete, &RHIDevice::DeviceDesc::type);
        auto device = app.CreateDevice({.id = (discrete == adapters.end() ? adapters.front() : *discrete).id});
        if (!device->GetCapabilities().raytracingInline)
        {
            error = "Offline rendering requires Vulkan ray queries.";
            return false;
        }
        PipelineCache cache(*device.Get(), GLOBAL_ALLOC);
        JobSystem jobs({.workerCount = std::clamp(std::thread::hardware_concurrency(), 1u, 8u),
                        .maxJobs = 4096,
                        .maxBarriers = 64,
                        .readyQueueSize = 4096,
                        .allocator = GLOBAL_ALLOC,
                        .name = "Scene bake"});
        Scene scene(device.Get(), &jobs);
        if (!Upload(scene, data, library, &jobs, error))
            return false;
        auto publish = [&]()
        {
            scene.Commit();
            while (!scene.gpu->BeginTextureFrame(true, &error))
            {
                if (!error.empty())
                    return false;
                device->WaitIdle();
            }
            // Publish CPU-deformed geometry before a bake borrows it or a Play
            // pose starts another dynamic update. The UI does this between frames.
            auto prepare = BuildScenePreparation(device, cache, &jobs, *scene.gpu);
            prepare->BeginExecute();
            SubmitEditorGraph(*prepare);
            device->WaitIdle();
            prepare->ReleaseAfterGPUCompletion();
            return true;
        };
        if ((!capture.play || targets.probes || targets.reflections || targets.lightmap) && !publish())
            return false;
        if (targets.probes || targets.reflections)
        {
            auto contributors = scene.CreateBakeScene(true);
            if (!contributors)
            {
                error = "Probe baking requires a visible static mesh contributing to baked GI.";
                return false;
            }
            if (targets.probes)
                for (auto& region : data.probeRegions)
                {
                    if (!data.ProbeVisible(region))
                        continue;
                    auto settings = ProbeSettings(region, data.ProbeWorldGrid(region));
                    auto field = ConstructShared<FProbeVolume>(GLOBAL_ALLOC);
                    if (!BakeProbeVolume(device, cache, &jobs, *contributors, settings, *field, error))
                        return false;
                    field->sourceHash = data.ProbeSourceHash(*field);
                    region.field = std::move(field);
                }
            if (targets.reflections)
                for (auto& component : data.components)
                {
                    if (component.type != "ReflectionProbe")
                        continue;
                    auto owner = std::ranges::find(scene.nodes, component.owner, &Node::documentID);
                    if (owner == scene.nodes.end() || !owner->visible)
                        continue;
                    auto& probe = component.reflection;
                    auto origin = probe.Origin(owner->OriginWorld());
                    ProbeBake bake;
                    if (!bake.BeginReflection(device, cache, &jobs, *contributors, origin, probe.width, probe.samples,
                                              {}, error))
                        return false;
                    while (!bake.Complete())
                        if (!bake.Advance(*contributors, error))
                            return false;
                    auto cube = ConstructShared<FTexture>(GLOBAL_ALLOC, GLOBAL_ALLOC);
                    if (!bake.FinishReflection(*cube, probe.referenceSH, &jobs, error))
                        return false;
                    probe.bakedOrigin = origin;
                    probe.capture = std::move(cube);
                }
        }
        if (targets.lightmap)
        {
            if (!BakeOfflineLightmap(scene, device, cache, &jobs, error))
                return false;
            data.lightmap = std::move(scene.lightmap);
        }
        if (!capture.path.empty())
        {
            CameraSettings settings;
            if (!scene.renderSettings.Empty())
                scene.renderSettings.Apply(settings, scene.gpu->textureStreaming);
            if (settings.blasLODError > 0)
            {
                (void)scene.gpu->SetStaticMeshLOD(settings.blasLODError);
                scene.gpu->Join();
                float active;
                if (scene.gpu->QueryStaticMeshLOD(active) != GPUScene::Result::Ready || active != settings.blasLODError)
                {
                    error = "Could not prepare the requested BLAS LOD for capture.";
                    return false;
                }
                if (!capture.play && !publish())
                    return false;
            }
            if (capture.play)
            {
                // Play uses the same resource table as the authored snapshot. Keep
                // GPU bindings while publishing the last simulated pose and shading.
                scene.nodes = capture.play->nodes;
                scene.lights = capture.play->lights;
                scene.materials = capture.play->materials;
                scene.cameras = capture.play->cameras;
                if (!publish())
                    return false;
            }
            if (!scene.gpu->GetTLAS())
            {
                error = "No ray tracing geometry for the capture.";
                return false;
            }
            if (!RenderOffline(scene, device, cache, &jobs, capture, error))
                return false;
        }
        device->WaitIdle();
        return true;
    }
} // namespace Editor
