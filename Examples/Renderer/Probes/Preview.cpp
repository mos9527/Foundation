#include <Renderer/Rasterizer.hpp>
#include <stb_image_write.h>
#include "Example.hpp"

namespace ProbeExample
{
    struct ProbeHUD
    {
        ExampleFpsCounter fps;
        String stats;
        bool visible{true}, moving{true};
        float phase{}, skyMax{}, sunMax{};

        void Update(ExampleInputState& input, RendererConfig& cfg, FProbeVolume const& field, bool rayQueries,
                    Rooms& rooms, float dt, int height)
        {
            auto& receiver = rooms.receiver;
            float rate = fps.Update();
            if (input.KeyPressed(SDLK_H))
                visible = !visible;
            if (input.KeyPressed(SDLK_SPACE))
                moving = !moving;
            if (moving)
            {
                phase = std::fmod(phase + dt, two_pi<float>());
                receiver = 3.f * std::sin(phase);
            }
            if (!visible)
                return;

            Examples_BeginControls(input);
            Examples_PushScale(input, 1);
            Examples_PushColor(input, 104, 244, 203);
            Examples_Text(input,
                          Format("{} probes | {:.0f} FPS | {} probes | {} bricks | {:.2f} MiB",
                                 field.transfer.empty() ? "Static" : "PRT", rate, field.probes.size(),
                                 field.bricks.size(), double(field.StorageBytes()) / 1048576.));
            Examples_PopColor(input);
            Examples_Text(input, stats);

            // The shader mode numbers are also the public --debug values.
            constexpr const char* modes[] = {
                "Lit", "Bricks", "Validity", "Weights", "Irradiance", "Bake Only", "Specular Sky Visibility"};
            for (uint32_t mode : {0u, 5u, 4u, 6u, 1u, 2u, 3u})
            {
                if (mode)
                    Examples_SameLine(input, 5);
                bool selected = cfg.probeDebug == mode;
                if (selected)
                    Examples_PushColor(input, 104, 244, 203);
                if (Examples_Button(input, modes[mode]) && !selected)
                {
                    cfg.probeDebug = mode;
                    input.wantResizeOrRebuild = true;
                }
                if (selected)
                    Examples_PopColor(input);
            }
            // Keep the center of the two-room scene clear of controls.
            int rows = 4 + !field.transfer.empty() + !field.sun.empty();
            input.uiY = std::max(input.uiY, height - 16 - rows * input.uiLineHeight);
            if (rayQueries && !field.visibility.empty())
            {
                if (Examples_Button(input, cfg.probeExactVisibility ? "Visibility: Exact (RT)" : "Visibility: Baked"))
                {
                    cfg.probeExactVisibility = !cfg.probeExactVisibility;
                    input.wantResizeOrRebuild = true;
                }
                Examples_SameLine(input);
            }
            if (Examples_Button(input, moving ? "Pause sphere" : "Play sphere"))
                moving = !moving;
            if (!field.transfer.empty())
            {
                Examples_SameLine(input);
                if (Examples_Button(input,
                                    cfg.probeSpecularOcclusion ? "Specular sky occlusion: On"
                                                               : "Specular sky occlusion: Off"))
                {
                    cfg.probeSpecularOcclusion = !cfg.probeSpecularOcclusion;
                    input.wantResizeOrRebuild = true;
                }
            }
            if (Examples_Slider(input, "Sphere X", receiver, -3.f, 3.f, .05f, " m"))
            {
                moving = false;
                phase = std::asin(receiver / 3.f);
            }
            if (!field.transfer.empty())
                Examples_Slider(input, "Sky", rooms.sky, 0.f, skyMax, .05f);
            if (!field.sun.empty())
            {
                if (rooms.sun)
                {
                    Examples_Slider(input, "Sun", rooms.angle, -sunMax, sunMax, .5f, " deg");
                    if (std::abs(rooms.angle) > degrees(field.sunHalfArc) + .001f)
                    {
                        Examples_SameLine(input);
                        Examples_Text(input, "Bounce projected to arc");
                    }
                }
                else
                    Examples_Text(input, "Use --sun=0 to enable sun relighting");
            }
            Examples_Text(input, "H: hide UI | Space: play/pause sphere");
            Examples_Text(input, FExampleOrbitCamera::kControlsText);
            Examples_PopScale(input);
        }
    };

    static void Preview(ExampleVulkanContext& ctx, SDL_Window* window, Rooms& rooms, FProbeVolume const& volume,
                        argh::parser const& args, double seconds)
    {
        auto& gpu = rooms.gpu;
        bool headless = !window;
        bool reference = args["reference"];
        auto capture = args.params().find("capture");
        ProbeHUD hud;
        if (!reference)
        {
            auto load = args.params().find("load");
            size_t invalid = 0, moved = 0;
            for (auto& v : volume.visibility)
            {
                invalid += v.range == 0;
                moved += v.offset != float3(0);
            }
            hud.stats = Format("{} in {:.3f} s | {} x {} x {} base | {} invalid | {} relocated",
                               load != args.params().end() ? "Loaded" : "Baked", seconds, volume.grid.counts.x,
                               volume.grid.counts.y, volume.grid.counts.z, invalid, moved);
            std::fprintf(stderr, "Probe stats %zu probes, %zu bricks, %zu invalid, %zu moved, %zu bytes, %.3f s\n",
                         volume.probes.size(), volume.bricks.size(), invalid, moved, volume.StorageBytes(), seconds);
        }
        auto& receiver = rooms.receiver;
        hud.skyMax = std::max(8.f, rooms.sky);
        hud.sunMax = std::max(degrees(volume.sunHalfArc), std::abs(rooms.angle));
        hud.phase = std::asin(receiver / 3.f);
        hud.moving = args.params().find("receiver") == args.params().end();
        if (args["profile"] && !volume.transfer.empty())
            ProfileRelighting(rooms);

        ExampleInputState input;
        FExampleOrbitCamera camera{.center = {0, 1.45f, 0}, .radius = 8, .rot = quat(0, 0, 0, 1)};
        RendererUBO ubo{};
        ubo.ptMaxBounces = 4;
        ubo.adaptiveThreshold = 0;
        if (gpu.ProbeSunUnavailable())
            std::fprintf(stderr, "Bounced sun requires one directional light.\n");
        else if (gpu.ProbeSunOutOfRange())
            std::fprintf(stderr, "Sun bounce projected onto the baked arc.\n");
        RendererConfig cfg{};
        args("debug", 0) >> cfg.probeDebug;
        cfg.probeExactVisibility = args["exact"];
        cfg.probeSpecularOcclusion = !args["no-specular-occlusion"];
        // Keep indirect diffuse lighting probe-only, independently of live shadows and reflections.
        cfg.viewFlags &= ~to_integer(ViewFlagsBits::EnableRasterRTScreenIndirect);
        if (args["no-rt"])
            cfg.viewFlags = {};
        ResourceHandle readback = kInvalidHandle;
        uint64_t previous = SDL_GetTicksNS();
        while (true)
        {
            if (window)
            {
                Examples_BeginFrameInput(input);
                if (Examples_PollEvents(window, ctx, input))
                    break;
                uint64_t now = SDL_GetTicksNS();
                float dt = float(now - previous) * 1e-9f;
                previous = now;
                camera.Update(input, dt);
                hud.Update(input, cfg, volume, ctx.device->GetCapabilities().raytracingInline, rooms, dt,
                           int(ctx.renderer->GetSwapchainExtent().y));
                if (input.wantResizeOrRebuild)
                    Examples_ResetRenderer(ctx);
                rooms.Commit();
            }
            auto* r = ctx.renderer.get();
            if (input.wantResizeOrRebuild || headless)
            {
                r->BeginSetup();
                cfg.renderExtent = headless ? RHIExtent2D{800, 450} : Examples_RenderExtent(r->GetSwapchainExtent());
                auto resources = CreateGPUSceneRendererResources(r, &gpu);
                RendererOutputs out;
                if (reference)
                    Example_BuildExampleProgressivePathTracerRenderGraph(r, &ubo, resources, cfg, out);
                else
                    BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
                auto image = Examples_BuildTonemappingPass(r, &ubo, out, !headless);
                if (headless)
                    readback = Examples_ReadbackRGBA8(r, image, cfg.renderExtent);
                else
                    RenderUtils::createCSDebugTextPassBackBuffer(r, "Probe controls", Examples_HudLines(input));
                r->EndSetup();
                input.wantResizeOrRebuild = false;
            }
            gpu.UpdateUBO(ubo);
            Examples_UpdateCameraUBO(ubo, r, camera, cfg);
            if (window)
                Examples_NewFrame(window, ctx);
            else
            {
                if (args["profile"] && !reference)
                    ProfileLookup(r);
                uint32_t samples = 1;
                if (reference)
                    args("samples", 512) >> samples;
                samples = std::max(samples, 1u);
                while (ubo.accumulatedFrames < samples)
                {
                    ubo.ptSamplesPerPixel = std::min(4u, samples - ubo.accumulatedFrames);
                    Examples_NewFrame(r);
                    ubo.accumulatedFrames += ubo.ptSamplesPerPixel;
                }
                r->WaitForFrame();
                auto* pixels = r->DerefResource(readback).Get<RHIBuffer*>()->Map<unsigned char>();
                if (capture != args.params().end())
                    CHECK(
                        stbi_write_png(capture->second.c_str(), cfg.renderExtent.x, cfg.renderExtent.y, 4, pixels, 0));
                break;
            }
        }
    }
} // namespace ProbeExample

int main(int argc, char** argv)
{
    using namespace ProbeExample;
    argh::parser args(argc, argv);
    bool headless = args.params().count("capture") || args["test"] || args["profile"];
    SDL_Window* window = headless ? nullptr
                                  : SDL_CreateWindow(FOUNDATION_APPLICATION_TITLE("Baked diffuse probes"), 1120, 640,
                                                     Examples_SDLWindowFlagsVulkan);
    CHECK(headless || window);
    auto ctx = Examples_InitVulkan(window, argc, argv);
    if (args["test"])
        CheckProbes(ctx);
    GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, {});
    Rooms rooms(gpu, args);
    FProbeVolume volume;
    double seconds = 0;
    String error;
    if (!args["reference"])
        error = rooms.PrepareProbes(ctx, args, volume, seconds);
    else if (!headless || !ctx.device->GetCapabilities().raytracingInline)
        error = "The PT reference requires --capture and inline ray tracing.";
    else
        rooms.Commit();

    if (error.empty())
        Preview(ctx, window, rooms, volume, args, seconds);
    else
        std::fprintf(stderr, "%s\n", error.c_str());
    Examples_DestroyVulkan(window, ctx);
    return error.empty() ? 0 : 1;
}
