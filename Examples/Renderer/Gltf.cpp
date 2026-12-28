// Explore a glTF scene in its rest pose with an orbit camera.

// Usage: ExampleRenderer_Gltf [model.glb] [--frames=N] [--bake-apv=file.fapv | --load-apv=file.fapv]
#include <Asset/Importer/Curve.hpp>
#include <Asset/Importer/Gltf.hpp>
#include <Asset/Importer/Mesh.hpp>
#include <Bindings/ImGui.hpp>
#include <argh.h>
#include <imgui_impl_sdl3.h>
#include "GltfViewer.hpp"
#ifndef __ANDROID__
#include <Renderer/Rasterizer/ProbeBake.hpp>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include "Lightmap.hpp"
#endif

namespace
{
    struct Geometry
    {
        GeometryHandle handle{};
        FSerializedMesh mesh{GLOBAL_ALLOC};
        FSerializedCurve curve{};
        Vector<unsigned char> bytes{GLOBAL_ALLOC};
    };

    void UpdateWorld(Asset::FImportedScene& scene)
    {
        for (int i : scene.order)
        {
            auto& n = scene.nodes[i];
            n.world = (n.parent >= 0 ? scene.nodes[n.parent].world : mat4(1)) * n.rest.Matrix();
        }
    }

    void SetSceneLights(Asset::FImportedScene const& scene, Span<GSLight> lights)
    {
        lights[0] = {.flags = kGSLightTypeEnvironment, .color = scene.environment, .power = scene.environmentPower};
        for (size_t i = 0; i < scene.lights.size(); ++i)
        {
            auto& source = scene.lights[i];
            auto& light = lights[i + 1];
            light = source.light;
            auto& w = scene.nodes[source.node].world;
            light.position = float3(w[3]);
            light.direction = normalize(-float3(w[2]));
            light.power = source.EffectivePower();
            uint32_t type = light.flags & kGSLightTypeMask;
            if (type == kGSLightTypeRect || type == kGSLightTypeDisk)
            {
                float3 u(w[0]), v(-w[1]);
                bool disk = type == kGSLightTypeDisk;
                float a = std::max(1.e-6f, length(u) * light.params.x), b = std::max(1.e-6f, length(v) * light.params.y);
                light.dpdu = normalize(u) * (disk ? 1.f : a);
                light.dpdv = normalize(v) * (disk ? 1.f : b);
                light.params = {a, b, 0, 0};
                if (source.normalizePower)
                    light.power /= pi<float>() * (disk ? pi<float>() : 4.f) * a * b;
            }
        }
    }

#ifndef __ANDROID__
    bool BakeProbes(Asset::FImportedScene const& scene, FSerializedBounds bounds, GPUScene& gpu,
                    ExampleVulkanContext& ctx, argh::parser const& args, String& error)
    {
        ProbeBakeSettings settings;
        float margin = std::max(.01f, .01f * length(bounds.max - bounds.min));
        settings.grid = {bounds.min - margin, bounds.max + margin};
        auto extent = settings.grid.upper - settings.grid.lower;
        float spacing = std::max({extent.x, extent.y, extent.z}) / 12.f;
        auto read = [&](const char* key, auto& value)
        {
            auto it = args.params().find(key);
            if (it == args.params().end())
                return !args[key];
            auto& text = it->second;
            auto end = text.data() + text.size();
            auto [ptr, ec] = std::from_chars(text.data(), end, value);
            return ec == std::errc{} && ptr == end;
        };
        if (!read("spacing", spacing) || !std::isfinite(spacing) || spacing <= 0 ||
            !read("levels", settings.subdivisionLevels) || settings.subdivisionLevels > 2 ||
            !read("budget", settings.maxProbes) || settings.maxProbes > (1u << 20) ||
            !read("samples", settings.samples) || !settings.samples || settings.samples > (1u << 20) ||
            !read("bounces", settings.bounces) || settings.bounces > 16)
        {
            error = "Use positive --spacing in metres, --levels=0..2, --budget=0..1048576, "
                    "--samples=1..1048576 and --bounces=0..16.";
            return false;
        }
        settings.grid.SetSpacing(spacing);
        auto base = settings.grid.Size();
        if (!base || (settings.maxProbes && base > settings.maxProbes))
        {
            error = "Invalid APV grid or base grid exceeds the probe budget. Increase --spacing or --budget.";
            return false;
        }
        settings.visibility = true;
        settings.adaptive = settings.subdivisionLevels > 0;
        settings.precomputeRadianceTransfer = !args["no-prt"];
        settings.surfaceCache = !args["no-surface-cache"];
        auto counts = settings.grid.counts;
        Println("Baking APV: {}x{}x{} base grid, {} samples, {} bounces.", counts.x, counts.y, counts.z,
                settings.samples, settings.bounces);
        FProbeVolume volume;
        auto start = SDL_GetTicksNS();
        if (!BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, settings, volume, error))
            return false;
        volume.sourceHash = Asset::LightmapSourceHash(scene);
        auto& path = args.params().at("bake-apv");
        if (!SaveProbeVolume(path.c_str(), volume))
        {
            error = Format("Cannot write APV {}.", path);
            return false;
        }
        Println("Baked {} probes, {} bricks in {:.3f} s. Saved {}", volume.probes.size(), volume.bricks.size(),
                (SDL_GetTicksNS() - start) * 1.e-9, path);
        return true;
    }
#endif

    bool FinishSetup(SDL_Window* window, ExampleVulkanContext& ctx, const char* engine, const String& title)
    {
        // A cold path tracing pipeline can take seconds. Pump window messages but defer
        // swapchain changes until the renderer's compilation jobs have finished.
        auto setup = ctx.renderer->EndSetup(ctx.jobs->GetWorkerCount() == 0);
        if (!setup.IsEmpty())
        {
            SDL_SetWindowTitle(window, Format("Preparing {} - {}", engine, title).c_str());
            while (!setup.IsEmpty())
            {
                SDL_PumpEvents();
                if (SDL_HasEvent(SDL_EVENT_QUIT) || SDL_HasEvent(SDL_EVENT_WINDOW_CLOSE_REQUESTED))
                {
                    SDL_HideWindow(window);
                    ctx.jobs->Wait(setup);
                    return false;
                }
                SDL_Delay(1);
            }
            SDL_SetWindowTitle(window, title.c_str());
        }
        return true;
    }

    bool Show(Asset::FImportedScene& scene, SDL_Window* window, ExampleVulkanContext& ctx, int frames,
              argh::parser const& args, String& error, FProbeVolume const* field = nullptr)
    {
        Vector<Geometry> geometry(scene.meshes.size(), GLOBAL_ALLOC);
        Vector<FSerializedTexture> textures(GLOBAL_ALLOC);
        Vector<TextureHandle> handles(scene.textures.size(), GLOBAL_ALLOC);
        textures.reserve(scene.textures.size());
        GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, {});
        gpu.GetTexture2DPool()->Reserve(uint32_t(gpu.GetTexture2DPool()->GetStats().activeBindings + handles.size()));
        for (size_t i = 0; i < handles.size(); ++i)
        {
            auto const& texture = scene.textures[i];
            auto const& image = *texture.image;
            textures.push_back(SerializedFromTexture(image));
            auto blobs = image.BlobReader();
            if (gpu.UploadMaterialTexture(blobs, textures.back(), handles[i], texture.name.c_str(),
                                          texture.opaqueAlpha) != GPUScene::Result::InProgress)
                return false;
        }
        for (size_t i = 0; i < geometry.size(); ++i)
        {
            auto& src = scene.meshes[i];
            auto& dst = geometry[i];
            GPUScene::Result result;
            if (src.curve)
            {
                if (!Asset::PackCurve(*src.curve, dst.curve, dst.bytes))
                    return false;
                FBlobDeserializer blobs(dst.bytes);
                result = gpu.Upload(&blobs, dst.curve, dst.handle);
            }
            else
            {
                auto packed = Asset::PackMesh(src);
                dst.mesh = std::move(packed.first);
                dst.bytes = std::move(packed.second);
                FBlobDeserializer blobs(dst.bytes);
                result = gpu.Upload(&blobs, dst.mesh, dst.handle);
            }
            if (result != GPUScene::Result::InProgress)
                return false;
        }
        ExampleInputState input;
        while (gpu.Poll(0) == GPUScene::Result::InProgress)
        {
            if (window && Examples_PollEvents(window, ctx, input))
                return true;
            SDL_Delay(1);
        }
        for (auto h : handles)
            if (gpu.Query(h) != GPUScene::Result::Ready)
                return false;
        for (auto const& g : geometry)
            if (gpu.Query(g.handle) != GPUScene::Result::Ready)
                return false;
        ProbeVolumeHandle probes;
        if (field && gpu.Upload(*field, probes) != GPUScene::Result::Ready)
        {
            error = "Could not upload the APV.";
            return false;
        }
        GltfViewer panel;
        panel.sceneLights = !window || field;
        panel.sceneLightCount = uint32_t(scene.lights.size());
        auto publishScene = [&]
        {
            auto tables = gpu.BeginScene(uint32_t(scene.instances.size()), uint32_t(scene.materials.size()),
                                         panel.sceneLights ? uint32_t(scene.lights.size() + 1) : 2, false, 0, field ? 1 : 0);
            if (field)
                tables.probeVolumes[0] = probes;
            for (size_t i = 0; i < scene.materials.size(); ++i)
            {
                tables.materials[i] = scene.materials[i];
                Asset::RemapTextures(tables.materials[i], [&](uint32_t index) { return handles[index].index; });
            }
            auto bounds = FSerializedBounds::Empty();
            for (size_t i = 0; i < scene.instances.size(); ++i)
            {
                auto const& instance = scene.instances[i];
                auto world = scene.nodes[instance.node].world;
                auto t = Asset::Transform::FromMatrix(world);
                auto const& mesh = scene.meshes[instance.mesh];
                tables.instances[i] = {.transform = t.position,
                                       .rotation = t.rotation,
                                       .scale = t.scale,
                                       .materialIndex = uint32_t(instance.material),
                                       .resourceIndex = geometry[instance.mesh].handle.index,
                                       .type = mesh.curve ? kGSInstanceTypeCurve : kGSInstanceTypeMesh};
                auto box = mesh.curve ? mesh.curve->bounds : geometry[instance.mesh].mesh.bounds;
                for (int mask = 0; mask < 8; ++mask)
                    bounds += float3(world *
                                     float4(mask & 1 ? box.max.x : box.min.x, mask & 2 ? box.max.y : box.min.y,
                                            mask & 4 ? box.max.z : box.min.z, 1));
            }
            if (panel.sceneLights)
                SetSceneLights(scene, tables.lights);
            else
            {
                tables.lights[0] = {.flags = kGSLightTypeEnvironment, .color = float3(.5f), .power = panel.skyStrength};
                const float3 dir = panel.sunDirection;
                tables.lights[1] = {.flags = kGSLightTypeDirectional,
                                    .color = float3(1),
                                    .power = panel.sunStrength,
                                    .direction = dot(dir, dir) > 1e-8f ? normalize(dir) : float3(0, -1, 0)};
            }
            gpu.EndScene(tables, panel.config.ptLightBVHIncludeEmissiveClusters ? to_integer(kDefaultGPUSceneUpdateFlags) : 0u);
            return bounds;
        };
        auto bounds = publishScene();
#ifndef __ANDROID__
        if (!window)
        {
            if (args.params().contains("bake-apv"))
                return BakeProbes(scene, bounds, gpu, ctx, args, error);
            return BakeGltfLightmap(scene, gpu, ctx, args, error);
        }
#endif
        auto const caps = ctx.device->GetCapabilities();
        if (!caps.meshShaders && !caps.raytracingInline)
        {
            error = "The viewer requires mesh shaders or hardware ray queries.";
            return false;
        }
        const FExampleOrbitCamera home{.center = (bounds.min + bounds.max) * .5f,
                                       .radius = std::max(.1f, length(bounds.max - bounds.min) * 1.4f),
                                       .rot = quat(0, 0, 0, 1)};
        auto camera = home;
        if (!caps.meshShaders)
            panel.pipeline = RendererKind::Realtime;
        if (!caps.raytracingInline)
            panel.config.viewFlags &= ~ViewFlagsBits::EnableRasterRTShadows;
        if (field)
            panel.config.viewFlags &= ~ViewFlagsBits::EnableRasterRTScreenIndirect;
        panel.ubo.focalDistance = home.radius;
        const auto title = Format("{} - {}", FOUNDATION_APPLICATION_TITLE("glTF viewer"), scene.name);
        SDL_SetWindowTitle(window, title.c_str());
        ImGui_ImplFoundation_SetupContextWithDefaultStyles();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigDpiScaleFonts = false;
        auto& style = ImGui::GetStyle();
        style.FramePadding = {6, 4};
        style.ItemSpacing = {6, 5};
        style.Colors[ImGuiCol_TextDisabled] = {.65f, .68f, .72f, 1};
        auto& colors = style.Colors;
        colors[ImGuiCol_CheckMark] = colors[ImGuiCol_TabSelectedOverline] = {1, .7f, .38f, 1};
        colors[ImGuiCol_TabSelected] = colors[ImGuiCol_TabDimmedSelected] = {.40f, .28f, .19f, 1};
        colors[ImGuiCol_TabHovered] = colors[ImGuiCol_HeaderHovered] = {.50f, .33f, .20f, 1};
        colors[ImGuiCol_SliderGrab] = {.60f, .40f, .23f, 1};
        colors[ImGuiCol_SliderGrabActive] = {.80f, .51f, .25f, 1};
        ImGui_ImplFoundation_Init(ctx.device.Get(), window);
        uint64_t previous = SDL_GetTicksNS();
        while (frames != 0)
        {
            Examples_BeginFrameInput(input);
            if (Examples_PollEvents(window, ctx, input, nullptr, ImGui_ImplFoundation_ProcessEvent))
                break;
            ImGui_ImplFoundation_NewFrame();
            // Limit the panel to about a third of a small high-DPI viewport.
            style.FontScaleDpi = std::clamp(SDL_GetDisplayContentScale(SDL_GetDisplayForWindow(window)),
                                            1.f, std::max(1.f, io.DisplaySize.x / 1060.f));
            ImGui::NewFrame();
            if (io.WantCaptureMouse)
            {
                input.orbitDelta = input.panDelta = {};
                input.zoomDelta = 0;
            }
            if (io.WantCaptureKeyboard)
                input.move = {};
            else if (input.KeyPressed(SDLK_H))
                panel.visible = !panel.visible;
            bool resetCamera = panel.Draw(camera, caps, gpu);
            resetCamera |= !io.WantCaptureKeyboard && input.KeyPressed(SDLK_R);
            ImGui::EndFrame();
            if (resetCamera)
                camera = home;
            const auto extent = Examples_RenderExtent(ctx.renderer->GetSwapchainExtent(), panel.scale * .01f);
            panel.rebuild |= panel.updateLights || input.wantResizeOrRebuild || panel.config.renderExtent != extent;
            panel.config.renderExtent = extent;
            uint64_t now = SDL_GetTicksNS();
            camera.aspect = float(extent.x) / extent.y;
            const bool moved = camera.Update(input, float(now - previous) * 1e-9f);
            previous = now;
            panel.reset |= resetCamera || panel.rebuild;
            if (moved || panel.reset)
                panel.ubo.accumulatedFrames = 0;
            if (panel.reset)
                ++panel.ubo.ptDenoiseHistoryEpoch;
            panel.reset = false;
            if (panel.rebuild)
            {
                Examples_ResetRenderer(ctx);
                if (panel.updateLights)
                {
                    publishScene();
                    panel.updateLights = false;
                }
                auto* r = ctx.renderer.get();
                r->BeginSetup();
                panel.Build(r, gpu);
                ImGui_ImplFoundation_CreatePass(r, "ImGui", false, FSetupDefault{});
                if (!FinishSetup(window, ctx, panel.EngineName(), title))
                    break;
                previous = SDL_GetTicksNS();
                input.wantResizeOrRebuild = panel.rebuild = false;
            }
            panel.Update(ctx.renderer.get(), gpu, camera);
            auto frame = ctx.renderer->GetFrame();
            Examples_NewFrame(window, ctx);
            if (ctx.renderer->GetFrame() == frame)
                continue;
            panel.FrameSubmitted();
            if (frames > 0)
                --frames;
        }
        ctx.renderer.reset();
        ImGui_ImplFoundation_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        return true;
    }

    SDL_Window* OpenViewer()
    {
        auto* window = SDL_CreateWindow(FOUNDATION_APPLICATION_TITLE("glTF viewer"), 1280, 800,
                                        Examples_SDLWindowFlagsVulkan);
        CHECK(window);
        return window;
    }
} // namespace

int main(int argc, char** argv)
{
    argh::parser args{"g", "gpu", "frames"};
    args.parse(argc, argv);
    String model = args[1];
    int frames = -1;
    args("frames", -1) >> frames;
#ifndef __ANDROID__
    const bool help = args[{"h", "help"}];
    const bool bakeLightmap = args.params().contains("bake-lightmap");
    const bool loadLightmap = args.params().contains("load-lightmap");
    const bool bakeAPV = args.params().contains("bake-apv");
    const bool loadAPV = args.params().contains("load-apv");
    const int commands = bakeLightmap + loadLightmap + bakeAPV + loadAPV;
    if (help || commands > 1 || (commands && model.empty()) ||
        (args.params().contains("export") && !(loadLightmap || bakeLightmap)) ||
        args[{"bake-lightmap", "load-lightmap", "bake-apv", "load-apv", "export"}])
    {
        auto* out = help ? stdout : stderr;
        std::fprintf(
            out,
            "Usage: ExampleRenderer_Gltf [model.gltf|model.glb] [--gpu=N] [--frames=N] [one lighting command]\n"
            "  Omit the model to open a file picker. Lighting commands require a model path.\n"
            "  H toggles the renderer panel. R resets the view.\n"
            "  --bake-apv=file.fapv [--spacing=metres] [--levels=0..2] [--budget=N] [--samples=N] [--bounces=N]\n"
            "                       [--no-prt] [--no-surface-cache]\n"
            "  --load-apv=file.fapv  (use --frames=0 to verify without opening the viewer)\n"
            "  --bake-lightmap=file.flm [--unwrap | --grid] [--export=folder]\n"
            "  --load-lightmap=file.flm [--export=folder]\n"
            "Use --list-gpus to list devices.\n");
        std::fflush(out);
        return help ? 0 : 1;
    }
    if ((args["unwrap"] && args["grid"]) || (!bakeLightmap && args[{"unwrap", "grid"}]))
    {
        std::fprintf(stderr, "Use --unwrap or --grid with --bake-lightmap. Reload uses the saved layout.\n");
        return 1;
    }
    if (commands)
    {
        namespace fs = std::filesystem;
        auto path = args({"bake-lightmap", "load-lightmap", "bake-apv", "load-apv"}).str();
        std::error_code ec;
        auto input = fs::u8path(model);
        auto field = fs::u8path(path);
        if (path.empty() || fs::equivalent(input, field, ec))
        {
            std::fprintf(stderr, "Choose a lighting file separate from the source scene.\n");
            return 1;
        }
        if (args.params().contains("export"))
        {
            auto dir = fs::u8path(args.params().at("export"));
            for (auto name : {"Receivers.glb", "Unlit.glb", "Unlit.exr", "Unlit.png", "Direction.exr",
                              "Irradiance.exr", "manifest.json"})
                if (dir.empty() || fs::equivalent(input, dir / name, ec) || fs::equivalent(field, dir / name, ec) ||
                    fs::absolute(dir / name).lexically_normal() == fs::absolute(field).lexically_normal())
                {
                    std::fprintf(stderr, "Choose an export directory that keeps the input files separate.\n");
                    return 1;
                }
        }
        Asset::FImportedScene scene;
        String error;
        if (!Asset::ImportGltf(model.c_str(), scene, error) || scene.instances.empty() || scene.environmentMap)
        {
            std::fprintf(stderr, "Baked lighting needs a triangle scene with a constant sky. %s\n", error.c_str());
            return 1;
        }
        UpdateWorld(scene);
        if (loadLightmap)
        {
            if (ExportGltfLightmap(scene, path.c_str(), args, error))
                return 0;
            std::fprintf(stderr, "Lightmap failed. %s\n", error.c_str());
            return 1;
        }
        if (bakeLightmap)
        {
            using Layout = Asset::LightmapLayout;
            auto layout = args["unwrap"] ? Layout::Unwrap : args["grid"] ? Layout::Grid : Layout::Auto;
            if (!Asset::CookLightmapMeshes(scene, layout, error))
            {
                std::fprintf(stderr, "Lightmap cook failed. %s\n", error.c_str());
                return 1;
            }
        }
        else if (std::ranges::any_of(scene.instances, [&](auto const& i)
                                     { return i.skin >= 0 || scene.meshes[i.mesh].curve; }))
        {
            std::fprintf(stderr, "APV requires rigid triangle geometry.\n");
            return 1;
        }
        FProbeVolume volume;
        if (loadAPV)
        {
            if (!LoadProbeVolume(path.c_str(), volume))
            {
                std::fprintf(stderr, "Missing or invalid APV %s.\n", path.c_str());
                return 1;
            }
            if (volume.sourceHash != Asset::LightmapSourceHash(scene))
            {
                std::fprintf(stderr, "APV does not match the source scene. Rebuild it with --bake-apv.\n");
                return 1;
            }
            Println("Loaded APV {}: {} probes, {} bricks, {} samples, {} bounces.", path, volume.probes.size(),
                    volume.bricks.size(), volume.paths, volume.bounces);
            if (frames == 0)
                return 0;
        }
        auto* window = loadAPV ? OpenViewer() : nullptr;
        auto ctx = Examples_InitVulkan(window, argc, argv);
        bool ok = Show(scene, window, ctx, frames, args, error, loadAPV ? &volume : nullptr);
        Examples_DestroyVulkan(window, ctx);
        if (!ok)
            std::fprintf(stderr, "%s failed. %s\n", bakeLightmap ? "Lightmap" : "APV",
                         error.empty() ? "Check geometry and GPU uploads." : error.c_str());
        return ok ? 0 : 1;
    }
    if (model.empty())
    {
        if (args[{"l", "list-gpus"}])
        {
            Examples_InitVulkan(nullptr, argc, argv);
            return 0;
        }
        if (!SDL_Init(SDL_INIT_VIDEO))
        {
            std::fprintf(stderr, "Could not initialize the file picker. %s\n", SDL_GetError());
            return 1;
        }
        std::atexit(SDL_Quit);
        model = Examples_PromptForFile({"glTF models", "gltf;glb"});
        if (model.empty())
            return 0;
    }
#endif
    auto* window = OpenViewer();
    auto ctx = Examples_InitVulkan(window, argc, argv);
#ifdef __ANDROID__
    if (model.empty())
        model = ctx.app->ResolveRelativePathBase("Data/Assets/Course.glb");
#endif
    Asset::FImportedScene scene;
    String error;
    bool ok = Asset::ImportGltf(model.c_str(), scene, error) && !scene.instances.empty();
    if (ok)
    {
        UpdateWorld(scene);
        ok = Show(scene, window, ctx, frames, args, error);
    }
    if (!ok)
    {
        if (error.empty())
            error = scene.instances.empty() ? "The scene contains no geometry." : "Could not upload scene data.";
        std::fprintf(stderr, "Could not display %s. %s\n", model.c_str(), error.c_str());
        if (args[1].empty())
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Could not open glTF", error.c_str(), window);
    }
    Examples_DestroyVulkan(window, ctx);
    return ok ? 0 : 1;
}
