#include <Asset/Lightmap.hpp>
#include <Core/Hash.hpp>
#include <Math/Quantize.hpp>
#include <Renderer/Rasterizer/LightmapBake.hpp>
#include <atomic>
#include <bc7decomp.h>
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    struct PreviewAtlas
    {
        RHIDeviceScopedHandle<RHIBuffer> texels;
        Vector<float2> uv{GLOBAL_ALLOC};
    };

    struct LightmapPreview
    {
        uint32_t size{}, samples{}, bounces{};
        size_t receivers{};
        SharedPtr<PreviewAtlas> atlas;
        RHIDeviceScopedHandle<RHIBuffer> vertices;
        uint64_t layout{};
        uint32_t vertexCount{};
        uint64_t stamp{};
        size_t coverage{};
        double seconds{};
    };

    // The import worker owns a private CPU snapshot. Dropping a cancelled job
    // never releases GPU objects on the worker or publishes partial results.
    struct LightmapWork
    {
        struct Corner
        {
            float3 position;
            uint32_t instance;
            float2 atlasUV, uv;
            float3 normal;
            uint32_t padding;
            float4 tangent;
        };
        struct Pixel
        {
            FLightmapTexel sh;
            uint32_t unlit;
        };
        static_assert(sizeof(Corner) == 64 && sizeof(Pixel) == 32);

        Asset::FImportedScene source;
        Vector<SharedPtr<const Asset::Mesh>> meshes{GLOBAL_ALLOC};
        FLightmap map;
        Vector<FLightmapSurface> surfaces{GLOBAL_ALLOC};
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
            Tracing,
            Resolving
        } step{Waiting};
        uint64_t stamp{};
        double setupSeconds{};
        SharedPtr<LightmapWork> work = std::make_shared<LightmapWork>();
        JobHandle worker;
        UniquePtr<GPUScene> scene;
        LightmapBake bake;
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
        ImGui::SetItemTooltip("Choose the raster preview, Bake action and settings panel.");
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
        auto& map = lightmapJob->work->map;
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

    void Workspace::DrawLightmapper()
    {
        ImGui::SetNextWindowSize({UI::Pixels(388), 0}, ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("Lightmapper", &showLightmapper))
        {
            ImGui::End();
            return;
        }
        ImGui::SeparatorText("Static diffuse");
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
        ImGui::TextWrapped("xatlas packs visible rigid GI contributors into one atlas. Changes to lighting or geometry "
                           "cancel the bake.");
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
        else if (!device->GetCapabilities().raytracingInline)
            ImGui::TextWrapped("Baking requires inline ray tracing.");
        else if (!CanBakeLightmap())
            ImGui::TextWrapped("Pause playback, finish other jobs and make a mesh visible to bake.");
        ImGui::SeparatorText("Raster preview");
        ImGui::BeginDisabled(bool(lightmapJob));
        if (ImGui::RadioButton("Lightmap", bakeMode == BakeMode::Lightmap))
            SetBakeMode(BakeMode::Lightmap);
        ImGui::SameLine();
        if (ImGui::RadioButton("Unlit", bakeMode == BakeMode::Unlit))
            SetBakeMode(BakeMode::Unlit);
        ImGui::EndDisabled();
        if (bakeMode == BakeMode::Lightmap)
        {
            ImGui::Checkbox("Lighting only", &lightmapOnly);
            ImGui::TextWrapped("Evaluate directional SH using the surface normal and material textures.");
        }
        else
            ImGui::TextWrapped("Show the flattened diffuse and emission atlas. Uses the same bake.");
        ImGui::SliderFloat("Exposure", &lightmapEV, -8.f, 8.f, "%+.2f EV");
        if (lightmap)
        {
            auto& m = *lightmap;
            ImGui::Text("%u x %u    %u spp    %u bounces", m.size, m.size, m.samples, m.bounces);
            ImGui::Text("%zu receivers    %.1f%% coverage    %.2f s", m.receivers,
                        100. * lightmap->coverage / (m.size * m.size), lightmap->seconds);
            if (ImGui::Button("Clear preview"))
                lightmap.reset();
        }
        else
            ImGui::TextDisabled("Base colors until the first bake.");
        if (!lightmapStatus.empty())
            ImGui::TextWrapped("%s", lightmapStatus.c_str());
        ImGui::TextWrapped("Excluded rigid meshes show base color and emission. Skinned meshes and curves are hidden "
                           "in the baked preview. Play and still renders keep their original lighting.");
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
            auto& source = work.source;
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

            Vector<uint32_t> remap(scene.meshes.size(), UINT32_MAX, GLOBAL_ALLOC);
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
                if (remap[inst.mesh] == UINT32_MAX)
                {
                    remap[inst.mesh] = uint32_t(work.meshes.size());
                    work.meshes.push_back(mesh.source);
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
                source.instances.push_back({node(inst.node), material, -1, remap[inst.mesh]});
            }
            if (source.instances.empty())
            {
                error = "Enable Contribute to baked GI on at least one visible rigid mesh.";
                return false;
            }
            return true;
        }

        void Prepare(LightmapWork& work)
        {
            auto& src = work.source;
            for (auto& mesh : work.meshes)
            {
                if (work.cancelled)
                    return;
                src.meshes.push_back(*mesh);
            }
            for (auto& t : src.textures)
            {
                if (work.cancelled)
                    return;
                if (!DecodeImage(t))
                {
                    work.error = "Cannot read a BC7 material texture.";
                    return;
                }
            }
            work.stage = "Packing UVs";
            if (!work.cancelled &&
                !Asset::PrepareLightmap(src, Asset::LightmapLayout::Unwrap, work.map, work.surfaces, work.error,
                                        &work.cancelled) &&
                work.error.empty())
                work.error = "Could not prepare lightmap receivers.";
        }

        void Resolve(LightmapWork& work)
        {
            auto& map = work.map;
            auto& src = work.source;
            if (work.cancelled)
                return;
            Asset::PadLightmap(map, work.surfaces);
            if (work.cancelled)
                return;
            Vector<float4> image(GLOBAL_ALLOC);
            if (!Asset::ResolveLightmap(src, map, Asset::LightmapOutput::Unlit, map.size, image, work.error))
            {
                if (work.error.empty())
                    work.error = "Failed to resolve the unlit atlas.";
                return;
            }
            if (work.cancelled)
                return;
            work.pixels.resize(image.size());
            for (size_t i = 0; i < image.size(); ++i)
                work.pixels[i] = {map.texels[i], quantizeRGB9E5(float3(image[i]))};
        }

        // Only the corner stream depends on the dense live instance IDs. Recreate
        // it when visibility or ordering changes and share the completed atlas.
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

        auto PreviewBuffer(RHIDevice* device, size_t bytes)
        {
            return device->CreateBuffer({.resource = {.heap = RHIDeviceHeapType::Upload,
                                                      .hostAccess = RHIResourceHostAccess::WriteOnly,
                                                      .coherent = true},
                                         .usage = RHIBufferUsageBits::StorageBuffer,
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
            size_t count = 0;
            auto rigid = [&](SceneMeshInstance const& inst)
            {
                auto& m = scene.meshes[inst.mesh];
                return m.source && !m.source->curve && m.skin < 0;
            };
            for (auto& inst : scene.instances)
                if (scene.nodes[inst.node].visible && rigid(inst))
                    count += scene.meshes[inst.mesh].source->indices.size();
            field.vertexCount = uint32_t(count);
            field.vertices = PreviewBuffer(device, count * sizeof(LightmapWork::Corner));
            auto* out = field.vertices->Map<LightmapWork::Corner>();
            uint32_t id = 0;
            size_t corner = 0;
            for (auto& inst : scene.instances)
            {
                if (!scene.nodes[inst.node].visible)
                    continue;
                auto liveID = id++;
                if (!rigid(inst))
                    continue;
                auto& mesh = *scene.meshes[inst.mesh].source;
                for (auto index : mesh.indices)
                {
                    auto& v = mesh.vertices[index];
                    auto uv = inst.contributeGI ? field.atlas->uv[corner++] : float2(-1);
                    *out++ = {v.position, liveID, uv, v.uv, v.normal, 0, float4(v.tangent, v.bitangentSign)};
                }
            }
            CHECK(corner == field.atlas->uv.size());
            return result;
        }

        void UploadPreview(RHIDevice* device, LightmapWork& work, LightmapPreview& field)
        {
            field.atlas = std::make_shared<PreviewAtlas>();
            field.atlas->uv = std::move(work.map.cornerUV);
            size_t bytes = work.pixels.size() * sizeof(LightmapWork::Pixel);
            field.atlas->texels = PreviewBuffer(device, bytes);
            std::memcpy(field.atlas->texels->Map<uint8_t>(), work.pixels.data(), bytes);
            field.size = work.map.size;
            field.samples = work.map.samples;
            field.bounces = work.map.bounces;
            field.receivers = work.map.bindings.size();
            field.coverage = work.surfaces.size();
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
        case LightmapJob::Tracing:
            p.fraction = job.bake.Progress();
            p.stage = p.fraction < 0 ? "Preparing pipeline" : "Tracing";
            p.setupSeconds = job.setupSeconds;
            break;
        case LightmapJob::Resolving:
            p.stage = "Resolving atlas";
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
            lightmap.reset();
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
            job.scene = scene->CreateBakeScene(false);
            if (!job.scene || job.scene->GetInstanceCount() != work.source.instances.size())
                return fail("Scene changed before lightmap tracing.");
            if (!job.bake.Begin(device, *pipelineCache, jobs.get(), *job.scene, work.surfaces, work.map, work.error))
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
            job.bake.Finish(work.map);
            job.scene.reset();
            job.step = LightmapJob::Resolving;
            job.worker = importJobs->CreateJob("Resolve lightmap", [data = job.work] { Resolve(*data); });
            return;
        }
        LightmapPreview preview;
        UploadPreview(device.Get(), work, preview);
        auto result = BindPreview(device.Get(), *scene, preview);
        result->stamp = job.stamp;
        jobTimer.Pause();
        result->seconds = jobTimer.Elapsed();
        LOG(Editor, LogInfo, "Baked lightmap {}x{}, {} receivers, {} texels, {} spp in {:.3f} s", result->size,
            result->size, result->receivers, result->coverage, result->samples, result->seconds);
        lightmap = std::move(result);
        completedTask = "Lightmap";
        lightmapJob.reset();
        for (auto& [id, v] : views)
            if (v.LightmapView())
                v.rebuild = true;
    }

    void CameraView::BuildLightmapPreview(RendererOutputs& out, RendererResources const& res)
    {
        auto* r = graph.get();
        auto field = lightmap;
        auto size = extent;
        out.extent = size;
        ubo.fbWidth = float(size.x);
        ubo.fbHeight = float(size.y);
        auto color = [&](const char* name, RHIResourceFormat format)
        {
            return r->CreateResource(
                name,
                RHITextureDesc{.usage = RHITextureUsageBits::RenderTarget | RHITextureUsageBits::SampledImage,
                               .extent = {size.x, size.y, 1},
                               .format = format});
        };
        out.debugOutput = color("Baked lighting", RHIResourceFormat::R8G8B8A8Unorm);
        out.instanceID = color("Lightmap instance IDs", RHIResourceFormat::R32Uint);
        out.depth = r->CreateResource(
            "Lightmap depth",
            RHITextureDesc{.usage = RHITextureUsageBits::DepthStencil | RHITextureUsageBits::SampledImage,
                           .extent = {size.x, size.y, 1},
                           .format = RHIResourceFormat::D32SignedFloat});
        out.globalUBO = r->CreateResource(
            "Lightmap view",
            RHIBufferDesc{.usage = RHIBufferUsageBits::TransferDestination | RHIBufferUsageBits::UniformBuffer,
                          .size = sizeof(RendererUBO)});
        r->CreatePass(
            "Lightmap camera", RHIDeviceQueueType::Graphics, 0, [=](PassHandle p, Renderer* g)
            { g->BindBufferCopyDst(p, out.globalUBO); }, [=, this](PassHandle, Renderer* g, RHICommandList* cmd)
            { cmd->UpdateBuffer(g->DerefResource(out.globalUBO).Get<RHIBuffer*>(), 0, AsBytes(AsSpan(ubo))); });
        auto corners = r->CreateResource("Lightmap corners", field->vertices.Get());
        auto pixels = r->CreateResource("Lightmap atlas", field->atlas->texels.Get());
        auto sampler = r->CreateSampler(MakeTextureSamplerDesc(config));
        struct Push
        {
            uint32_t size, unlit, lightingOnly;
            float exposure;
        };
        r->CreatePass(
            "Lightmapper preview", RHIDeviceQueueType::Graphics, 0,
            [=](PassHandle p, Renderer* g)
            {
                auto path = g->GetApplication()->ResolveRelativePathBase("Data/Shaders/EditorLightmap.spv");
                g->BindShader(p, RHIShaderStageBits::Vertex, "vertMain", path);
                g->BindShader(p, RHIShaderStageBits::Fragment, "fragMain", path);
                constexpr auto fs = RHIPipelineStageBits::FragmentShader;
                g->BindBufferUniform(p, out.globalUBO, RHIPipelineStageBits::AllGraphics, "globalParams");
                g->BindBufferStorageRead(p, corners, RHIPipelineStageBits::VertexShader, "corners");
                g->BindBufferStorageRead(p, res.instanceBuffer, RHIPipelineStageBits::VertexShader, "instances");
                g->BindBufferStorageRead(p, pixels, fs, "lightmap");
                g->BindBufferStorageRead(p, res.materialBuffer, fs, "materials");
                g->BindTextureSampler(p, sampler, "textureSampler");
                g->BindDescriptorSetRead(p, "gTextures2D", res.textures2D->GetDescriptorSetLayout());
                g->BindPushConstant(p, RHIShaderStageBits::Fragment, 0, sizeof(Push));
                auto range = RHITextureSubresourceRange::Create();
                g->BindTextureRTV(p, out.debugOutput, {.format = RHIResourceFormat::R8G8B8A8Unorm, .range = range});
                g->BindTextureRTV(p, out.instanceID, {.format = RHIResourceFormat::R32Uint, .range = range});
                g->BindTextureDSV(p, out.depth,
                                  {.format = RHIResourceFormat::D32SignedFloat,
                                   .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
                using State = RHIPipelineState::PipelineStateDesc;
                g->PassSetRasterizerFlags(
                    p, {.cullMode = State::Rasterizer::CullNone},
                    {.depthTest = true, .depthWrite = true, .depthCompareOp = State::DepthStencil::GreaterEqual});
            },
            [=, this](PassHandle p, Renderer* g, RHICommandList* cmd)
            {
                g->CmdSetPipeline(p, cmd);
                g->CmdBindDescriptorSet(p, cmd, "gTextures2D", res.textures2D->GetDescriptorSet());
                g->CmdSetPushConstant(p, cmd, RHIShaderStageBits::Fragment, 0,
                                      Push{field->size, bakeMode == BakeMode::Unlit, lightingOnly, lightmapEV});
                g->CmdBeginGraphics(p, cmd, size,
                                    {{{RHIAttachmentLoadOp::Clear, {.12f, .13f, .15f, 1.f}},
                                      {RHIAttachmentLoadOp::Clear, float4(std::bit_cast<float>(UINT32_MAX))}}},
                                    {RHIAttachmentLoadOp::Clear, {0.f, 0}});
                cmd->SetViewport(0, 0, size.x, size.y, 0, 1, true)
                    .SetScissor(0, 0, size.x, size.y)
                    .Draw(field->vertexCount);
                cmd->EndGraphics();
            });
    }
} // namespace Editor
