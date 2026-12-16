#include "LightmapInspector.hpp"
#include <Core/Hash.hpp>
#include <Math/Quantize.hpp>
#include <RenderCore/ImmediateContext.hpp>
#include <Renderer/Rasterizer/LightmapBake.hpp>
#include <atomic>
#include <Asset/Importer/Mesh.hpp>
#include <bc7decomp.h>
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    struct PreviewAtlas
    {
        RHIDeviceScopedHandle<RHIBuffer> texels;
        SharedPtr<const LightmapResult> data;
    };

    struct LightmapPreview
    {
        uint32_t size{}, samples{}, bounces{};
        size_t receivers{};
        SharedPtr<PreviewAtlas> atlas;
        RHIDeviceScopedHandle<RHIBuffer> bindings;
        uint64_t layout{};
        uint64_t stamp{};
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
        SharedPtr<LightmapWork> work = std::make_shared<LightmapWork>();
        JobHandle worker;
        UniquePtr<GPUScene> scene;
        LightmapBake bake;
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
            !scene->instanceNodes.empty() && device->GetCapabilities().raytracingInline;
    }

    void Workspace::RequestLightmap()
    {
        if (!CanBakeLightmap() || !CheckBakeMipBudget("Lightmap bake"))
            return;
        lightmapJob = std::make_shared<LightmapJob>();
        auto& map = lightmapJob->work->result.map;
        map.size = lightmapSize;
        map.samples = lightmapSamples;
        map.bounces = lightmapBounces;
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

    void Workspace::ClearLightmap()
    {
        lightmapInspector.reset();
        lightmap.reset();
        lightmapStatus.clear();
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
        if (!lightmap || ImGui::CollapsingHeader("Bake settings"))
        {
            ImGui::BeginDisabled(bool(lightmapJob));
            ImGui::SetNextItemWidth(UI::Pixels(144));
            if (ImGui::BeginCombo("Atlas size", Format("{} x {}", lightmapSize, lightmapSize).c_str()))
            {
                for (int n : {128, 256, 512, 1024, 2048, 4096})
                    if (ImGui::Selectable(Format("{} x {}", n, n).c_str(), lightmapSize == n))
                        lightmapSize = n;
                ImGui::EndCombo();
            }
            ImGui::SetNextItemWidth(UI::Pixels(144));
            ImGui::InputInt("Samples per texel", &lightmapSamples, 64, 256);
            lightmapSamples = std::clamp(lightmapSamples, 1, 1 << 20);
            ImGui::SetNextItemWidth(UI::Pixels(144));
            ImGui::SliderInt("Bounces", &lightmapBounces, 0, 16);
            ImGui::EndDisabled();
            ImGui::TextDisabled("One atlas for visible rigid GI contributors.");
        }
        ImGui::BeginDisabled(!CanBakeLightmap());
        if (ImGui::Button("Bake lightmap"))
            RequestLightmap();
        ImGui::EndDisabled();
        if (lightmapJob)
        {
            ImGui::SameLine();
            if (ImGui::Button("Cancel"))
                CancelLightmap();
            if (lightmapJob)
                UI::TimedProgressBar(LightmapProgress(), ImGui::GetContentRegionAvail().x, ImGui::GetFrameHeight());
        }
        else if (lightmap)
        {
            ImGui::SameLine();
            ImGui::BeginDisabled(bool(lightmapExport));
            if (ImGui::Button(lightmapExport ? "Exporting..." : "Export..."))
                ImGui::OpenPopup("Export lightmap");
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Clear result"))
                ClearLightmap();
        }
        else if (!device->GetCapabilities().raytracingInline)
            ImGui::TextWrapped("Baking requires inline ray tracing.");
        else if (!CanBakeLightmap())
            ImGui::TextWrapped("Pause playback, finish other jobs and make a mesh visible to bake.");
        ImGui::Separator();
        ImGui::BeginDisabled(bool(lightmapJob));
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
        if (lightmap)
        {
            auto& m = *lightmap;
            ImGui::Text("%u x %u    %u spp    %u bounces", m.size, m.size, m.samples, m.bounces);
            ImGui::Text("%zu receivers    %.1f%% coverage    %.2f s", m.receivers,
                        100. * lightmap->coverage / (m.size * m.size), lightmap->seconds);
            DrawLightmapInspector(*this, LightmapData());
        }
        else
            ImGui::TextDisabled("Base colors until the first bake.");
        if (!lightmapStatus.empty())
            ImGui::TextWrapped("%s", lightmapStatus.c_str());
        if (!lightmap)
            ImGui::TextWrapped("Lightmap keeps specular highlights and excluded lights live. "
                               "Turn off Contribute to baked GI on skinned meshes and curves. "
                               "Play and still renders keep their original lighting.");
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
            auto result = std::make_shared<FTexture>(GLOBAL_ALLOC);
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

            std::map<const Asset::Mesh*, uint32_t> remap;
            Vector<int> materials(scene.materials.size(), -1, GLOBAL_ALLOC);
            Vector<uint32_t> textures(scene.textures.size(), UINT32_MAX, GLOBAL_ALLOC);
            // Follow the dense bake table, independently of the viewport's live pick IDs.
            for (auto& inst : scene.instances)
            {
                if (!inst.contributeGI || !scene.nodes[inst.node].visible)
                    continue;
                auto& mesh = scene.meshes[inst.mesh];
                if (!mesh.source || mesh.source->curve || mesh.skin >= 0 || mesh.source->vertices.empty() ||
                    mesh.source->indices.empty())
                {
                    error =
                        Format("Disable Contribute to baked GI on skinned, curve or unavailable geometry. Check '{}'.",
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
        void Prepare(LightmapWork& work)
        {
            work.stage = "Cooking lightmap geometry";
            work.uploads.resize(work.originals.size());
            for (size_t i = 0; i < work.result.meshes.size(); ++i)
            {
                if (work.cancelled)
                    return;
                if (work.result.meshes[i])
                    continue;
                auto mesh = std::make_shared<Asset::Mesh>(*work.originals[i]);
                if (!Asset::CookLightmapMesh(*mesh, work.error, &work.cancelled))
                {
                    work.error = Format("Mesh {}. {}", i, work.error);
                    return;
                }
                if (work.cancelled)
                    return;
                auto packed = Asset::PackMesh(*mesh);
                auto& upload = work.uploads[i];
                upload = ConstructUnique<CookedGeometry>(GLOBAL_ALLOC);
                upload->mesh = std::move(packed.first);
                // The upload queue can outlive cancellation of the worker or its owning job.
                upload->backing = AssetBytes::FromOwned({packed.second.begin(), packed.second.end()});
                work.result.meshes[i] = std::move(mesh);
            }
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

        SharedPtr<LightmapPreview> BindPreview(RHIDevice* device, Scene const& scene, LightmapPreview const& src)
        {
            auto result = std::make_shared<LightmapPreview>();
            auto& field = *result;
            field.atlas = src.atlas;
            field.size = src.size;
            field.samples = src.samples;
            field.bounces = src.bounces;
            field.receivers = src.receivers;
            field.coverage = src.coverage;
            field.seconds = src.seconds;
            field.stamp = src.stamp;
            field.layout = PreviewLayout(scene);
            auto& data = *field.atlas->data;
            field.bindings = BindingBuffer(device, scene.instanceNodes.size() * sizeof(GSLightmapBinding));
            auto* table = field.bindings->Map<GSLightmapBinding>();
            size_t receiver = 0, liveID = 0;
            for (auto& inst : scene.instances)
            {
                if (!scene.nodes[inst.node].visible)
                    continue;
                auto& row = table[liveID++];
                row = {};
                if (!inst.contributeGI)
                    continue;
                auto& binding = data.map.bindings[receiver++];
                auto& mesh = scene.lightmapMeshes.at(scene.meshes[inst.mesh].source);
                CHECK(mesh.source == data.meshes[binding.primitive]);
                row.scaleOffset = float4(binding.scale, binding.offset);
                uint32_t type;
                GSInstanceFlags flags;
                scene.gpu->ResolveGeometry(mesh.geometry, row.primitiveOffset, type, flags);
            }
            CHECK(liveID == scene.instanceNodes.size() && receiver == data.map.bindings.size());
            return result;
        }

        void UploadPreview(RHIDevice* device, LightmapJob& job)
        {
            auto& field = job.preview;
            auto& work = *job.work;
            field.atlas = std::make_shared<PreviewAtlas>();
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
            field.size = work.result.map.size;
            field.samples = work.result.map.samples;
            field.bounces = work.result.map.bounces;
            field.receivers = work.result.map.bindings.size();
            field.coverage = work.coverage;
            field.atlas->data = std::make_shared<LightmapResult>(std::move(work.result));
        }
    } // namespace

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
            p.fraction = job.bake.Progress();
            p.stage = p.fraction < 0 ? "Preparing pipeline" : "Tracing";
            p.setupSeconds = job.setupSeconds;
            break;
        case LightmapJob::Resolving:
            p.stage = "Resolving atlas";
            break;
        case LightmapJob::Publishing:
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

    void Workspace::CheckLightmap()
    {
        auto stamp = scene->BakeStamp(false);
        if (lightmapJob && lightmapJob->step != LightmapJob::Waiting && lightmapJob->stamp != stamp)
        {
            CancelLightmap();
            lightmapStatus = "Lightmap bake cancelled because lighting or geometry changed.";
        }
        if (lightmap && lightmap->stamp == stamp && lightmap->layout != PreviewLayout(*scene))
            lightmap = BindPreview(device.Get(), *scene, *lightmap);
        if (lightmap && lightmap->stamp != stamp)
        {
            ClearLightmap();
            lightmapStatus = "Scene lighting or geometry changed. Bake again to update the preview.";
            for (auto& [id, v] : views)
                if (v.lightmap)
                    v.rebuild = true;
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
            job.worker = importJobs->CreateJob("Prepare lightmap", [data = job.work] { Prepare(*data); });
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
            if (!job.bake.Begin(device, *pipelineCache, jobs.get(), *job.scene, work.surfaces, work.result.map, work.error))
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
        auto result = BindPreview(device.Get(), *scene, job.preview);
        result->stamp = job.stamp;
        jobTimer.Pause();
        result->seconds = jobTimer.Elapsed();
        LOG(Editor, LogInfo, "Baked lightmap {}x{}, {} receivers, {} texels, {} spp in {:.3f} s", result->size,
            result->size, result->receivers, result->coverage, result->samples, result->seconds);
        lightmapInspector.reset();
        lightmap = std::move(result);
        completedTask = "Lightmap";
        lightmapJob.reset();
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
