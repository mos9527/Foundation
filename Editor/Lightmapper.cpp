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
    struct LightmapPreview
    {
        uint32_t size{}, samples{}, bounces{};
        size_t receivers{};
        RHIDeviceScopedHandle<RHIBuffer> vertices, texels;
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
            uint32_t material;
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
        Vector<Corner> vertices{GLOBAL_ALLOC};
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
        ImGui::TextWrapped(
            "xatlas packs visible rigid meshes into one atlas. Changes to lighting or geometry cancel the bake.");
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
        ImGui::TextWrapped("Preview only. The scene document, Play and still renders keep their original lighting.");
        ImGui::End();
    }

    namespace
    {
        // Track committed inputs, excluding camera motion, selection and APV settings.
        // Asset meshes and images are immutable. Their identity is enough for a session-local preview.
        uint64_t LightmapStamp(Scene const& scene)
        {
            auto h = kFNV1a64OffsetBasis;
            auto add = [&](auto const& v) { h = FNV1a64CombineBytes(h, &v, sizeof(v)); };
            for (auto& inst : scene.instances)
            {
                auto& node = scene.nodes[inst.node];
                if (!node.visible)
                    continue;
                add(inst.node);
                add(node.world);
                add(inst.material);
                add(scene.meshes[inst.mesh].source.get());
                add(scene.materials[inst.material]);
            }
            for (auto& t : scene.textures)
                add(t.image.get());
            add(scene.environmentMap.get());
            add(scene.useEnvironmentMap);
            for (uint32_t i = 0; i < scene.gpu->GetLightCount(); ++i)
                add(scene.gpu->GetLight(i));
            return h;
        }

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
            source.nodes = scene.nodes;
            source.materials = scene.materials;
            source.textures = scene.textures;
            source.environment = scene.environment;
            source.environmentPower = scene.environmentPower;
            for (auto& l : scene.lights)
                if (scene.nodes[l.node].visible)
                    source.lights.push_back(l);
            Vector<uint32_t> remap(scene.meshes.size(), UINT32_MAX, GLOBAL_ALLOC);
            // Keep exactly the order of Scene::Commit for picking and material indices.
            for (auto& inst : scene.instances)
            {
                if (!scene.nodes[inst.node].visible)
                    continue;
                auto& mesh = scene.meshes[inst.mesh];
                if (!mesh.source || mesh.source->curve || mesh.skin >= 0 || mesh.source->vertices.empty() ||
                    mesh.source->indices.empty())
                {
                    error = Format("Hide skinned, curve or unavailable geometry before baking. Check '{}'.",
                                   scene.nodes[inst.node].name);
                    return false;
                }
                if (remap[inst.mesh] == UINT32_MAX)
                {
                    remap[inst.mesh] = uint32_t(work.meshes.size());
                    work.meshes.push_back(mesh.source);
                }
                source.instances.push_back({inst.node, inst.material, -1, remap[inst.mesh]});
            }
            if (source.instances.size() != scene.gpu->GetInstanceCount())
            {
                error = "Scene changed before lightmap bake. Retry after the upload completes.";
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

            // Draw the original indexed corners, including chart splits. The
            // cooked meshlet stream can have a different vertex and LOD order.
            auto& vertices = work.vertices;
            vertices.resize(map.cornerUV.size());
            size_t c = 0;
            for (auto& b : map.bindings)
            {
                auto& inst = src.instances[b.instance];
                auto& m = src.meshes[b.primitive];
                auto w = src.nodes[inst.node].world;
                auto normal = transpose(inverse(mat3(w)));
                float sign = determinant(mat3(w)) < 0 ? -1.f : 1.f;
                for (auto i : m.indices)
                {
                    auto& v = m.vertices[i];
                    vertices[c] = {float3(w * float4(v.position, 1)),
                                   b.instance,
                                   map.cornerUV[c],
                                   v.uv,
                                   normal * v.normal,
                                   uint32_t(inst.material),
                                   float4(mat3(w) * v.tangent, v.bitangentSign * sign)};
                    ++c;
                }
            }
        }

        void UploadPreview(RHIDevice* device, LightmapWork const& work, LightmapPreview& field)
        {
            auto upload = [&](auto const& data)
            {
                size_t bytes = data.size() * sizeof(data[0]);
                auto buffer = device->CreateBuffer({.resource = {.heap = RHIDeviceHeapType::Upload,
                                                                 .hostAccess = RHIResourceHostAccess::WriteOnly,
                                                                 .coherent = true},
                                                    .usage = RHIBufferUsageBits::StorageBuffer,
                                                    .size = bytes});
                std::memcpy(buffer->Map<uint8_t>(), data.data(), bytes);
                return buffer;
            };
            field.size = work.map.size;
            field.samples = work.map.samples;
            field.bounces = work.map.bounces;
            field.receivers = work.map.bindings.size();
            field.coverage = work.surfaces.size();
            field.vertexCount = uint32_t(work.vertices.size());
            field.vertices = upload(work.vertices);
            field.texels = upload(work.pixels);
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
        auto stamp = LightmapStamp(*scene);
        if (lightmapJob && lightmapJob->step != LightmapJob::Waiting && lightmapJob->stamp != stamp)
        {
            CancelLightmap();
            lightmapStatus = "Lightmap bake cancelled because lighting or geometry changed.";
        }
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
            job.stamp = LightmapStamp(*scene);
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
            if (!job.bake.Begin(device, *pipelineCache, jobs.get(), *scene->gpu, work.surfaces, work.map, work.error))
                return fail(work.error);
            job.step = LightmapJob::Tracing;
        }
        if (job.step == LightmapJob::Tracing)
        {
            if (!job.bake.Advance(*scene->gpu, work.error))
                return fail(work.error);
            if (!job.setupSeconds && job.bake.Progress() >= 0)
                job.setupSeconds = jobTimer.Elapsed();
            if (!job.bake.Complete())
                return;
            job.bake.Finish(work.map);
            job.step = LightmapJob::Resolving;
            job.worker = importJobs->CreateJob("Resolve lightmap", [data = job.work] { Resolve(*data); });
            return;
        }
        auto result = std::make_shared<LightmapPreview>();
        UploadPreview(device.Get(), work, *result);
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
        auto pixels = r->CreateResource("Lightmap atlas", field->texels.Get());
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
