// Explore stochastic transparency with overlapping panes, interwoven ribbons and nested shells.

#include <Renderer/Rasterizer/TAA.hpp>
#include <algorithm>
#include <argh.h>
#include <cmath>
#include <numeric>
#include <random>
#include <stb_image_write.h>
#include "Examples.hpp"

namespace
{
    constexpr uint32_t kMaxLayers = 128;
    constexpr float3 kX{1, 0, 0}, kY{0, 1, 0}, kZ{0, 0, 1};
    enum class Shape
    {
        Panes,
        Ribbons,
        Shells
    };
    enum class Order
    {
        Forward,
        Reverse,
        Shuffle
    };

    struct Settings
    {
        Shape shape{Shape::Panes};
        Order order{Order::Forward};
        ExampleRenderer mode{ExampleRenderer::Raster};
        uint32_t layers{9};
        float alpha{.24f}, speed{18.f}, angle{};
        bool playing{}, accumulate{true};
    };

    FExampleOrbitCamera Home()
    {
        return {.center = {0, -.12f, 0},
                .radius = 8.6f,
                .rot = angleAxis(radians(-35.f), kY) * angleAxis(radians(-13.f), kX),
                .fovY = radians(35.f)};
    }

    // Both meshes are a single strip around an aperture. The ribbon undulates in
    // depth so different parts of the same pair of layers exchange front/back.
    FImportedMesh MakeStrip(bool ribbon)
    {
        constexpr uint32_t segments = 160;
        FImportedMesh mesh(GLOBAL_ALLOC);
        auto& indices = mesh.lods.emplace_back(GLOBAL_ALLOC).indices;
        for (uint32_t i = 0; i < segments; ++i)
        {
            float u = float(i) / segments;
            float a = two_pi<float>() * u;
            float x = std::cos(a), y = std::sin(a);
            float3 radial{x, y, 0}, tangent{-y, x, 0};
            for (float side : {0.f, 1.f})
            {
                float3 p, n = kZ, t = tangent;
                if (ribbon)
                {
                    float r = 1.f + .92f * side;
                    p = radial * r + kZ * (.78f * std::sin(3 * a));
                    t = normalize(tangent * r + kZ * (2.34f * std::cos(3 * a)));
                    n = normalize(cross(radial, t));
                }
                else
                {
                    // Superellipse outside, circular cutout inside.
                    float radius = 1.28f / std::pow(std::pow(x, 8.f) + std::pow(y, 8.f), .125f);
                    p = side ? radial * radius : radial * .64f + .17f * kX;
                }
                mesh.vertices.push_back({p, n, t, -1.f, {u, side}});
            }
            uint32_t j = 2 * i, next = 2 * ((i + 1) % segments);
            indices.insert(indices.end(), {j, j + 1, next, next, j + 1, next + 1});
        }
        return mesh;
    }

    GeometryHandle Upload(GPUScene& gpu, FImportedMesh mesh)
    {
        mesh.Optimize();
        mesh.ClusterizeDAG();
        mesh.Quantize();
        GeometryHandle handle;
        CHECK(gpu.Upload(mesh, handle) == GPUScene::Result::Ready);
        return handle;
    }

    float3 Spectrum(float t)
    {
        constexpr float3 colors[] = {{.06f, 1.f, .58f},  {.008f, .53f, 1.f}, {.12f, .055f, 1.f},
                                     {.71f, .02f, .66f}, {1.f, .045f, .10f}, {1.f, .55f, .035f}};
        float x = t * (std::size(colors) - 1);
        uint32_t i = std::min(uint32_t(x), uint32_t(std::size(colors) - 2));
        return mix(colors[i], colors[i + 1], x - i);
    }

    struct Sculpture
    {
        GeometryHandle pane, ribbon, sphere;
        std::minstd_rand random{9527};

        void Submit(GPUScene& gpu, Settings const& s, bool shadows)
        {
            auto scene = gpu.BeginScene(s.layers + 1, s.layers + 1, 3, true);
            Array<uint32_t, kMaxLayers> order;
            auto end = order.begin() + s.layers;
            std::iota(order.begin(), end, 0u);
            if (s.order == Order::Reverse)
                std::reverse(order.begin(), end);
            if (s.order == Order::Shuffle)
                std::shuffle(order.begin(), end, random);

            // Keep identities, transforms and the material table independent of submission order.
            quat spin = angleAxis(s.angle, kY);
            for (uint32_t row = 0; row < s.layers; ++row)
            {
                uint32_t id = order[row];
                float t = s.layers == 1 ? .5f : float(id) / (s.layers - 1);
                GSInstance layer{.materialIndex = id};
                switch (s.shape)
                {
                case Shape::Panes:
                    layer.resourceIndex = pane.index;
                    layer.transform = spin * (kZ * (3.8f * (t - .5f)));
                    layer.rotation = spin * angleAxis(.86f * (t - .5f), kZ);
                    break;
                case Shape::Ribbons:
                    layer.resourceIndex = ribbon.index;
                    layer.rotation = spin * angleAxis(two_pi<float>() * id / (3 * s.layers), kZ);
                    layer.transform = spin * (kZ * (.7f * (t - .5f)));
                    break;
                case Shape::Shells:
                    layer.resourceIndex = sphere.index;
                    layer.scale = float3(1.96f - 1.35f * t);
                    layer.transform = spin * (kX * t);
                    break;
                }
                scene.instances[row] = layer;
                scene.instanceMotionIDs[row] = id;
                float3 color = Spectrum(s.shape == Shape::Shells ? std::sqrt(t) : t);
                scene.materials[id] = {.baseColorFactor = float4(color, s.alpha),
                                       .roughnessFactor = .46f,
                                       .ior = 1.5f,
                                       .specularFactor = 1,
                                       .specularColorFactor = float3(1)};
            }

            // A solid reference through the stack makes the attenuation easy to see.
            scene.instances.back() = {.transform = s.shape == Shape::Shells ? spin * kX : float3(0),
                                      .scale = float3(.46f),
                                      .materialIndex = s.layers,
                                      .resourceIndex = sphere.index};
            scene.instanceMotionIDs.back() = kMaxLayers;
            scene.materials.back() = {.baseColorFactor = {.94f, .94f, .94f, 1},
                                      .roughnessFactor = .24f,
                                      .ior = 1.5f,
                                      .specularFactor = 1,
                                      .specularColorFactor = float3(1)};
            scene.lights[0] = {.flags = kGSLightTypeEnvironment, .color = {.012f, .018f, .034f}, .power = 1};
            scene.lights[1] = {.flags = kGSLightTypeDirectional,
                               .color = {1, .96f, .91f},
                               .power = 3.4f,
                               .direction = normalize(float3(.55f, -1, -.72f))};
            if (shadows)
                scene.lights[1].flags |= to_integer(GSLightFlagsBits::UseShadow);
            scene.lights[2] = {.flags = kGSLightTypeDirectional,
                               .color = {.76f, .85f, 1},
                               .power = 2.6f,
                               .direction = normalize(float3(-.8f, -.5f, 1))};
            gpu.EndScene(scene);
        }
    };

    template <typename T>
    bool Choice(ExampleInputState& input, T& value, T option, StringView name)
    {
        Examples_SameLine(input, 6);
        bool selected = value == option;
        if (selected)
            Examples_PushColor(input, 104, 244, 203);
        bool clicked = Examples_Button(input, name);
        if (selected)
            Examples_PopColor(input);
        if (clicked)
            value = option;
        return clicked && !selected;
    }

    struct Hud
    {
        ExampleFpsCounter fps;
        bool visible{true}, debug{};

        // Read back the CPU submission rows, so shuffle is visible even after convergence.
        void DrawOrder(ExampleInputState& input, GPUScene const& gpu, int width) const
        {
            if (!visible || width < 900)
                return;
            uint32_t count = gpu.GetInstanceCount() - 1;
            uint32_t shown = std::min(count, 9u);
            input.uiX = width - 16 - 9 * (9 + 4 * int(shown) + (shown < count ? 4 : 0));
            input.uiY = 16;
            Examples_PushScale(input, 1);
            Examples_Text(input, "Submitted");
            for (uint32_t i = 0; i < shown; ++i)
            {
                uint32_t id = gpu.GetInstance(i).materialIndex;
                float3 rgb = float3(48) + 207.f * sqrt(float3(gpu.GetMaterial(id).baseColorFactor));
                Examples_SameLine(input, 9);
                Examples_PushColor(input, int(rgb.x), int(rgb.y), int(rgb.z));
                Examples_Text(input, Format("{:3}", id + 1));
                Examples_PopColor(input);
            }
            if (shown < count)
            {
                Examples_SameLine(input, 9);
                Examples_Text(input, "...");
            }
            Examples_PopScale(input);
        }

        bool Draw(ExampleInputState& input, Settings& s, FExampleOrbitCamera& camera, RendererConfig& cfg, bool hasRT,
                  int height, uint32_t samples)
        {
            if (input.KeyPressed(SDLK_H))
                visible = !visible;
            if (input.KeyPressed(SDLK_SPACE))
                s.playing = !s.playing;
            bool reset = false;
            auto resetView = [&]
            {
                camera = Home();
                s.angle = 0;
                s.playing = false;
                reset = true;
            };
            if (input.KeyPressed(SDLK_R))
                resetView();
            float rate = fps.Update();
            if (!visible)
                return reset;

            // Leave the upper left free for external performance overlays.
            Examples_BeginControls(input, 16, std::max(16, height - 16 - 10 * 18));
            Examples_PushScale(input, 1);
            Examples_PushColor(input, 104, 244, 203);
            Examples_Text(
                input,
                Format("Stochastic OIT  |  {} {}  |  {:.0f} FPS", s.layers, s.layers == 1 ? "layer" : "layers", rate));
            Examples_PopColor(input);
            Examples_Text(input, "Scene");
            reset |= Choice(input, s.shape, Shape::Panes, "Panes");
            reset |= Choice(input, s.shape, Shape::Ribbons, "Ribbons");
            reset |= Choice(input, s.shape, Shape::Shells, "Shells");
            Examples_Text(input, "Order");
            reset |= Choice(input, s.order, Order::Forward, "Forward");
            reset |= Choice(input, s.order, Order::Reverse, "Reverse");
            reset |= Choice(input, s.order, Order::Shuffle, "Shuffle/frame");
            Examples_Text(input, "View ");
            reset |= Choice(input, s.accumulate, false, "Single frame");
            reset |= Choice(input, s.accumulate, true, IsProgressivePT(s.mode) ? "Accumulate" : "TAA");
            if (s.accumulate && IsProgressivePT(s.mode))
            {
                Examples_SameLine(input, 6);
                Examples_Text(input, Format("{} spp", samples));
            }
            if (hasRT)
            {
                if (Examples_RendererSwitchButton(input, s.mode))
                {
                    cfg.viewFlags = ViewFlagsBits{};
                    input.wantResizeOrRebuild = true;
                }
            }
            else
                Examples_Text(input, "Raster");
            Examples_SameLine(input, 6);
            if (Examples_Button(input, debug ? "Less" : "Settings"))
                debug = !debug;

            float layers = float(s.layers);
            Examples_Slider(input, "Layers ", layers, 1, float(kMaxLayers), 1, "", true, 0);
            reset |= s.layers != uint32_t(layers);
            s.layers = uint32_t(layers);
            reset |= Examples_Slider(input, "Opacity", s.alpha, 0, 1, .01f, "", true, 2);
            Examples_Slider(input, "Spin   ", s.speed, 0, 90, 1, " deg/s", true, 0);
            if (Examples_Button(input, s.playing ? "Pause [Space]" : "Play [Space]"))
                s.playing = !s.playing;
            Examples_SameLine(input);
            if (Examples_Button(input, "Reset view [R]"))
                resetView();
            Examples_SameLine(input);
            Examples_Text(input, "Hide UI [H]");
            Examples_Text(input, FExampleOrbitCamera::kControlsText);
            if (debug)
            {
                input.uiY = std::max(16, height - 16 - 17 * input.uiLineHeight);
                input.wantResizeOrRebuild |= Examples_RendererFlagsControls(input, s.mode, cfg);
            }
            Examples_PopScale(input);
            return reset;
        }
    };

    ResourceHandle Setup(Renderer* r, GPUScene& gpu, Settings const& s, RendererConfig& cfg, RendererUBO& ubo,
                         TAAConfig const& taa, ExampleInputState const& input, bool capture)
    {
        r->BeginSetup();
        cfg.renderExtent = capture ? RHIExtent2D{1280, 720} : Examples_RenderExtent(r->GetSwapchainExtent());
        auto resources = CreateGPUSceneRendererResources(r, &gpu);
        RendererOutputs out;
        if (IsRaster(s.mode))
        {
            // Registering TAA also advances the G-buffer's blue-noise frame.
            RasterFeature features[] = {TAAFeature(&taa)};
            BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {features, s.accumulate ? 1u : 0u});
        }
        else
        {
            Example_BuildExampleRenderer(s.mode, r, &ubo, resources, cfg, out);
            if (IsRealtimePT(s.mode) && s.accumulate)
            {
                // Reuse the same screen-space resolve on the realtime tracer's two lighting buffers.
                RasterFeatureContext resolve{.renderer = r,
                                             .globals = &ubo,
                                             .extent = out.extent,
                                             .globalUBO = out.globalUBO,
                                             .diffuse = out.diffuse,
                                             .specular = out.specular,
                                             .aovFormat = out.aovFormat};
                TAAFeatureCallback(resolve, &taa);
                out.diffuse = resolve.diffuse;
                out.specular = resolve.specular;
            }
        }
        auto image = Examples_BuildTonemappingPass(r, &ubo, out, !capture);
        ResourceHandle readback = kInvalidHandle;
        if (capture)
            readback = Examples_ReadbackRGBA8(r, image, cfg.renderExtent);
        else
            RenderUtils::createCSDebugTextPassBackBuffer(r, "OIT controls", Examples_HudLines(input));
        r->EndSetup();
        return readback;
    }
} // namespace

int main(int argc, char** argv)
{
    argh::parser args(argc, argv);
    Settings s;
    std::string shape, order, mode;
    args("scene", "panes") >> shape;
    args("order", "forward") >> order;
    args("mode", "raster") >> mode;
    args("layers", s.layers) >> s.layers;
    args("alpha", s.alpha) >> s.alpha;
    s.accumulate = !args["single"];
    s.playing = args["play"];
    if (shape == "ribbons")
        s.shape = Shape::Ribbons;
    else if (shape == "shells")
        s.shape = Shape::Shells;
    else
        CHECK(shape == "panes");
    if (order == "reverse")
        s.order = Order::Reverse;
    else if (order == "shuffle")
        s.order = Order::Shuffle;
    else
        CHECK(order == "forward");
    if (mode == "progressive")
        s.mode = ExampleRenderer::ProgressivePT;
    else if (mode == "realtime")
        s.mode = ExampleRenderer::RealtimePT;
    else
        CHECK(mode == "raster");
    CHECK(s.layers >= 1 && s.layers <= kMaxLayers && s.alpha >= 0 && s.alpha <= 1);

    auto path = args.params().find("capture");
    bool capture = path != args.params().end();
    uint32_t frames{};
    args("frames", capture ? (s.accumulate ? 96 : 1) : 0) >> frames;
    CHECK(!capture || frames > 0);
    SDL_Window* window = capture
        ? nullptr
        : SDL_CreateWindow(FOUNDATION_APPLICATION_TITLE("Stochastic OIT"), 1280, 720, Examples_SDLWindowFlagsVulkan);
    CHECK(capture || window);
    auto ctx = Examples_InitVulkan(window, argc, argv);
    bool hasRT = ctx.device->GetCapabilities().raytracingInline;
    CHECK(hasRT || IsRaster(s.mode));
    GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, {});
    Sculpture sculpture{Upload(gpu, MakeStrip(false)), Upload(gpu, MakeStrip(true)),
                        Upload(gpu, Examples_MakeSphereMesh(1, 80, 40))};
    gpu.Join();

    RendererConfig cfg{.viewFlags = {}, .cullFlags = CullFlagsBits::Frustum};
    // Use one full-resolution lighting sample per pixel to isolate coverage noise.
    cfg.ptSharc = false;
    cfg.ptDenoise = false;
    RendererUBO ubo{};
    ubo.ptMaxBounces = 1;
    TAAConfig taa;
    ResourceHandle readback = kInvalidHandle;
    FExampleOrbitCamera camera = Home();
    ExampleInputState input;
    Hud hud;
    uint64_t last = SDL_GetTicksNS();
    bool wasMoving = false;
    while (true)
    {
        uint64_t now = SDL_GetTicksNS();
        float dt = capture ? 1.f / 60.f : std::min(.05f, float(now - last) * 1e-9f);
        last = now;
        bool reset = false, cameraMoved = false;
        if (window)
        {
            Examples_BeginFrameInput(input);
            if (Examples_PollEvents(window, ctx, input))
                break;
            bool accumulated = s.accumulate;
            reset = hud.Draw(input, s, camera, cfg, hasRT, int(ctx.renderer->GetSwapchainExtent().y),
                             ubo.accumulatedFrames);
            input.wantResizeOrRebuild |= accumulated != s.accumulate && !IsProgressivePT(s.mode);
            cameraMoved = camera.Update(input, dt);
        }

        float turn = s.playing ? s.speed * dt : 0.f;
        s.angle = std::fmod(s.angle + radians(turn), two_pi<float>());
        bool moving = turn > 0 || cameraMoved;
        // TAA averages at fixed screen coordinates. Decay history over roughly one degree of
        // spin and clamp brisk motion. Clamping stationary samples biases low alpha layers.
        taa.historyWeight = cameraMoved ? .75f : std::clamp(std::exp(-turn), .82f, .99f);
        taa.neighborhoodClamp = cameraMoved || turn > .4f;
        reset |= wasMoving != moving || (moving && IsProgressivePT(s.mode));
        wasMoving = moving;
        if (reset || input.wantResizeOrRebuild || turn > 0 || s.order == Order::Shuffle)
            sculpture.Submit(gpu, s, cfg.viewFlags & ViewFlagsBits::EnableRasterRTShadows);
        if (window)
            hud.DrawOrder(input, gpu, int(ctx.renderer->GetSwapchainExtent().x));
        if (input.wantResizeOrRebuild)
        {
            if (window)
                Examples_ResetRenderer(ctx);
            readback = Setup(ctx.renderer.get(), gpu, s, cfg, ubo, taa, input, capture);
            input.wantResizeOrRebuild = false;
            reset = true;
        }

        auto* r = ctx.renderer.get();
        if (reset || !s.accumulate)
            ubo.accumulatedFrames = 0;
        gpu.UpdateUBO(ubo);
        Examples_UpdateCameraUBO(ubo, r, camera, cfg);
        auto frame = r->GetFrame();
        if (window)
            Examples_NewFrame(window, ctx);
        else
            Examples_NewFrame(r);
        if (r->GetFrame() == frame)
            continue;
        ++ubo.accumulatedFrames;
        if (frames && --frames == 0)
        {
            if (capture)
            {
                r->WaitForFrame();
                auto* pixels = r->DerefResource(readback).Get<RHIBuffer*>()->Map<unsigned char>();
                CHECK(stbi_write_png(path->second.c_str(), cfg.renderExtent.x, cfg.renderExtent.y, 4, pixels, 0));
            }
            break;
        }
    }
    Examples_DestroyVulkan(window, ctx);
    return 0;
}
