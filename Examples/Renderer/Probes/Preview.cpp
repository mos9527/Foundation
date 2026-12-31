#include <Editor/DisplayPass.hpp>
#include <Renderer/Rasterizer.hpp>
#include <Renderer/Rasterizer/GTAO.hpp>
#include <Renderer/Rasterizer/TAA.hpp>
#include <stb_image_write.h>
#include "../ExampleImGui.hpp"
#include "Example.hpp"

namespace ProbeExample
{
    struct ProbePanel
    {
        String stats;
        bool visible{true}, moving{true}, enableTAA{}, enableGTAO{};
        float phase{}, skyMax{}, sunMax{};

        bool Update(ExampleInputState& input, RendererConfig& cfg, RendererUBO& ubo, FProbeVolume const& field, bool rayQueries,
                    DemoScene& demo, BrickOverlay& wires, float dt)
        {
            bool resetCamera = input.KeyPressed(SDLK_R);
            if (input.KeyPressed(SDLK_H))
                visible = !visible;
            if (input.KeyPressed(SDLK_B))
            {
                wires.visible = !wires.visible;
                input.wantResizeOrRebuild = true;
            }
            if (input.KeyPressed(SDLK_SPACE))
                moving = !moving;
            if (moving)
            {
                phase = std::fmod(phase + dt, two_pi<float>());
                demo.receiver = 3.f * std::sin(phase);
            }
            if (!visible)
                return resetCamera;

            auto& io = ImGui::GetIO();
            const float em = ImGui::GetFontSize();
            const float width = std::min(18.f * em, std::max(160.f, io.DisplaySize.x - 24));
            ImGui::SetNextWindowPos({io.DisplaySize.x - 12, 12}, ImGuiCond_Once, {1, 0});
            ImGui::SetNextWindowSizeConstraints({width, 0}, {width, std::max(120.f, io.DisplaySize.y - 24)});
            if (!ImGui::Begin(demo.rotunda ? "APV  /  Rotunda" : "APV  /  Rooms", nullptr,
                              ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDocking))
            {
                ImGui::End();
                return resetCamera;
            }

            ImGui::Text("%zu probes   %zu bricks   %.0f FPS", field.probes.size(), field.bricks.size(), io.Framerate);
            ImGui::TextDisabled("%u x %u x %u base   %s   %.2f MiB", field.grid.counts.x, field.grid.counts.y,
                                field.grid.counts.z, field.transfer.empty() ? "Static" : "PRT",
                                double(field.StorageBytes()) / 1048576.);
            ImGui::TextDisabled("%s", stats.c_str());

            auto& rebuild = input.wantResizeOrRebuild;
            ImGui::SeparatorText("Lighting");
            ImGui::PushItemWidth(-5.f * em);
            // Match the public --debug numbers, including the headless diagnostics.
            constexpr const char* modes[] = {
                "Lit", "Surface LOD", "Validity", "Weights", "Irradiance", "Bake Only", "Specular Sky Visibility"};
            int view = int(cfg.probeDebug);
            if (ImGui::Combo("View", &view, modes, IM_ARRAYSIZE(modes)))
            {
                cfg.probeDebug = uint32_t(view);
                rebuild = true;
            }
            if (rayQueries && !field.validity.empty())
            {
                rebuild |= ImGui::Checkbox("Exact visibility (RT)", &cfg.probeExactVisibility);
                ImGui::SetItemTooltip("Trace to the final probe positions instead of using baked visibility masks.");
            }
            if (!field.cellVisibility.empty())
            {
                ImGui::BeginDisabled(field.sharedFaces.empty() || (rayQueries && cfg.probeExactVisibility));
                rebuild |= ImGui::Checkbox("Shared face visibility", &cfg.probeSharedVisibility);
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("%s", field.sharedFaces.empty() ? "No shared face corrections in this bake." :
                                      "Blend disputed corners and recover missed probes on matching surfaces. Exact RT bypasses both.");
                ImGui::EndDisabled();
            }
            if (!field.transfer.empty())
                rebuild |= ImGui::Checkbox("Specular sky occlusion", &cfg.probeSpecularOcclusion);
            ImGui::BeginDisabled(cfg.probeDebug != 0);
            rebuild |= ImGui::Checkbox("TAA", &enableTAA);
            ImGui::SetItemTooltip("Accumulate subpixel camera samples in the Lit view.");
            ImGui::EndDisabled();
            ImGui::SameLine();
            rebuild |= ImGui::Checkbox("GTAO", &enableGTAO);
            ImGui::BeginDisabled(cfg.probeDebug != 0 || (rayQueries && cfg.probeExactVisibility));
            if (ImGui::SliderFloat("Noise", &ubo.probeNoiseRadius, 0.f, .05f, "%.3f m", ImGuiSliderFlags_AlwaysClamp))
                ubo.accumulatedFrames = 0;
            ImGui::SetItemTooltip("APV sample radius along the surface. Zero disables noise. TAA averages a moving pattern.");
            ImGui::EndDisabled();

            ImGui::SeparatorText("Placement");
            wires.Controls(input);

            ImGui::SeparatorText("Scene");
            ImGui::Checkbox("Animate sphere  [Space]", &moving);
            if (ImGui::SliderFloat("Sphere X", &demo.receiver, -3.f, 3.f, "%.2f m", ImGuiSliderFlags_AlwaysClamp))
            {
                moving = false;
                phase = std::asin(demo.receiver / 3.f);
            }
            if (!field.transfer.empty())
                ImGui::SliderFloat("Sky", &demo.sky, 0.f, skyMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            if (!field.sun.empty())
            {
                if (demo.sun)
                {
                    ImGui::SliderFloat("Sun", &demo.angle, -sunMax, sunMax, "%.1f deg", ImGuiSliderFlags_AlwaysClamp);
                    if (std::abs(demo.angle) > degrees(field.sunHalfArc) + .001f)
                        ImGui::TextDisabled("Bounce projected to baked arc");
                }
                else
                    ImGui::TextDisabled("Use --sun=0 to relight the sun");
            }
            ImGui::PopItemWidth();
            ImGui::Separator();
            resetCamera |= ImGui::Button("Reset camera  [R]");
            ImGui::SetItemTooltip("%s", FExampleOrbitCamera::kControlsText);
            ImGui::SameLine();
            if (ImGui::Button("Hide  [H]"))
                visible = false;
            ImGui::End();
            return resetCamera;
        }
    };

    struct MemorySnapshot
    {
        size_t bytes{}, blocks{}, localBytes{}, localBlocks{};
    };

    static MemorySnapshot MeasureMemory(RHIDevice* device)
    {
        RHIDeviceMemoryStats stats(GLOBAL_ALLOC);
        device->QueryMemoryStats(stats);
        MemorySnapshot snapshot{stats.total.allocationBytes, stats.total.blockBytes};
        for (auto const& heap : stats.heaps)
            if (heap.deviceLocal)
            {
                snapshot.localBytes += heap.allocationBytes;
                snapshot.localBlocks += heap.blockBytes;
            }
        return snapshot;
    }

    static void Preview(ExampleVulkanContext& ctx, SDL_Window* window, DemoScene& demo, FProbeVolume const& volume,
                        BrickOverlay& wires, argh::parser const& args, double seconds)
    {
        auto& gpu = demo.gpu;
        bool headless = !window;
        bool reference = args["reference"];
        auto capture = args.params().find("capture");
        RendererDesc rendererDesc{.asyncCompute = !args["no-async"], .aliasTemporal = !args["exclusive-history"]};
        String memory;
        args("memory", "auto") >> memory;
        if (memory == "independent")
            rendererDesc.transientMemory = TransientMemoryMode::Independent;
        else if (memory == "zero")
            rendererDesc.transientMemory = TransientMemoryMode::ZeroOffset;
        else if (memory == "offset")
            rendererDesc.transientMemory = TransientMemoryMode::Offset;
        else
            CHECK_MSG(memory == "auto", "Expected --memory=independent, zero, offset or auto");
        if (!rendererDesc.asyncCompute || !rendererDesc.aliasTemporal || memory != "auto")
            Examples_ResetRenderer(ctx, rendererDesc);
        uint32_t width = 800, frames = 1;
        args("width", 800) >> width;
        args("frames", 1) >> frames;
        CHECK(width >= 16 && width <= 4096 && frames > 0);
        ProbePanel panel;
        if (!reference)
        {
            auto load = args.params().find("load");
            size_t invalid = 0;
            for (uint32_t i = 0; i < volume.probes.size(); ++i)
                invalid += !volume.ProbeValid(i);
            size_t moved = demo.relocated;
            panel.stats = Format("{} {:.2f}s   {} invalid", load != args.params().end() ? "Loaded" : "Baked",
                                 seconds, invalid);
            if (load == args.params().end())
                panel.stats += Format("   {} moved", moved);
            std::fprintf(stderr, "Probe stats %zu probes, %zu bricks, %zu invalid, %zu moved, %zu bytes, %.3f s\n",
                         volume.probes.size(), volume.bricks.size(), invalid, moved, volume.StorageBytes(), seconds);
        }
        auto& receiver = demo.receiver;
        panel.skyMax = std::max(8.f, demo.sky);
        panel.sunMax = std::max(degrees(volume.sunHalfArc), std::abs(demo.angle));
        panel.phase = std::asin(receiver / 3.f);
        panel.moving = args.params().find("receiver") == args.params().end();
        if (args["profile"] && !volume.transfer.empty())
            ProfileRelighting(demo);

        ExampleInputState input;
        FExampleOrbitCamera camera{.center = {0, 1.45f, 0}, .radius = 8, .rot = quat(0, 0, 0, 1)};
        if (demo.rotunda)
            camera = {.center = {0, 2.35f, 0}, .radius = 15.2f,
                      .rot = angleAxis(radians(-40.f), float3(0, 1, 0)) * angleAxis(radians(-17.f), float3(1, 0, 0))};
        const auto home = camera;
        RendererUBO ubo{};
        if (demo.rotunda)
            ubo.lodThreshold = 0; // Preserve the thin trim when backing out to inspect coarse tiles.
        ubo.ptMaxBounces = 4;
        if (gpu.ProbeSunUnavailable())
            std::fprintf(stderr, "Bounced sun requires one directional light.\n");
        else if (gpu.ProbeSunOutOfRange())
            std::fprintf(stderr, "Sun bounce projected onto the baked arc.\n");
        // Start with the Editor's Basic lighting. Even with --rt, diffuse GI comes only from probes.
        const bool rt = args["rt"] && !args["no-rt"];
        RendererConfig cfg{.viewFlags = {}, .rasterDenoiser = rt ? RasterDenoiser::Auto : RasterDenoiser::Raw};
        if (rt)
            cfg.viewFlags = ViewFlagsBits::EnableRasterRTShadows | ViewFlagsBits::EnableRasterRTScreenReflections;
        const GTAOConfig gtao{};
        const TAAConfig taa{};
        panel.enableGTAO = args["gtao"];
        panel.enableTAA = (args["taa"] || (demo.rotunda && window)) && !args["no-taa"];
        args("noise", ubo.probeNoiseRadius) >> ubo.probeNoiseRadius;
        ubo.probeNoiseRadius = std::clamp(ubo.probeNoiseRadius, 0.f, .05f);
        args("debug", 0) >> cfg.probeDebug;
        cfg.probeExactVisibility = args["exact"];
        cfg.probeSharedVisibility = !args["no-shared-faces"];
        cfg.probeSpecularOcclusion = !args["no-specular-occlusion"];
        ResourceHandle readback = kInvalidHandle;
        if (window)
            Examples_InitImGui(window, ctx);
        uint64_t previous = SDL_GetTicksNS();
        while (true)
        {
            if (window)
            {
                if (!Examples_BeginImGuiFrame(window, ctx, input))
                    break;
                uint64_t now = SDL_GetTicksNS();
                float dt = float(now - previous) * 1e-9f;
                previous = now;
                const auto sky = demo.sky, angle = demo.angle;
                const bool reset = panel.Update(input, cfg, ubo, volume, ctx.device->GetCapabilities().raytracingInline,
                                                demo, wires, dt);
                ImGui::EndFrame();
                if (reset)
                    camera = home;
                // The TAA resolve uses same-pixel history. Discard it on camera and lighting edits.
                if (camera.Update(input, dt) || reset || sky != demo.sky || angle != demo.angle || input.wantResizeOrRebuild)
                    ubo.accumulatedFrames = 0;
                if (input.wantResizeOrRebuild)
                    Examples_ResetRenderer(ctx, rendererDesc);
                demo.Commit();
            }
            auto* r = ctx.renderer.get();
            const bool useTAA = panel.enableTAA && !reference && !cfg.probeDebug;
            if (input.wantResizeOrRebuild || headless)
            {
                const auto before = headless ? MeasureMemory(ctx.device.Get()) : MemorySnapshot{};
                r->BeginSetup();
                cfg.renderExtent = headless ? RHIExtent2D{width, width * 9 / 16}
                                            : Examples_RenderExtent(r->GetSwapchainExtent());
                auto resources = CreateGPUSceneRendererResources(r, &gpu);
                RendererOutputs out;
                if (reference)
                    Example_BuildExampleProgressivePathTracerRenderGraph(r, &ubo, resources, cfg, out);
                else
                {
                    RasterFeature features[2];
                    size_t count = 0;
                    if (panel.enableGTAO)
                        features[count++] = GTAOFeature(&gtao);
                    if (useTAA)
                        features[count++] = TAAFeature(&taa);
                    BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {features, count});
                }
                auto image = Examples_BuildTonemappingPass(r, &ubo, out, !headless);
                if (wires.visible)
                {
                    if (!wires.buffer)
                        wires.Upload(ctx.device.Get(), volume);
                    wires.AddPass(r, out, image);
                }
                if (headless)
                    readback = Examples_ReadbackRGBA8(r, image, cfg.renderExtent);
                else
                    ImGui_ImplFoundation_CreatePass(r, "ImGui", false, FSetupDefault{});
                r->EndSetup();
                if (headless)
                {
                    const auto after = MeasureMemory(ctx.device.Get());
                    auto const& s = r->GetTransientMemoryStats();
                    std::fprintf(stderr,
                        "Frame graph %ux%u mode=%s independent=%zu zero=%zu offset=%zu allocated=%zu aliases=%zu "
                        "nonzero=%zu fallback=%zu exclusiveHistory=%zu rotating=%zu "
                        "vmaBefore=%zu vmaAfter=%zu blocksBefore=%zu blocksAfter=%zu "
                        "localBefore=%zu localAfter=%zu localBlocksBefore=%zu localBlocksAfter=%zu\n",
                        cfg.renderExtent.x, cfg.renderExtent.y, memory.c_str(), size_t(s.logicalBytes),
                        size_t(s.zeroOffsetBytes), size_t(s.offsetBytes), size_t(s.allocatedBytes), s.sharedObjects,
                        s.nonzeroOffsets, s.fallbacks, size_t(s.exclusiveHistoryBytes), s.rotatingAliases,
                        before.bytes, after.bytes, before.blocks, after.blocks,
                        before.localBytes, after.localBytes, before.localBlocks, after.localBlocks);
                }
                input.wantResizeOrRebuild = false;
            }
            gpu.UpdateUBO(ubo);
            auto updateCamera = [&]
            {
                float2 jitter{};
                if (useTAA)
                    jitter = Editor::RasterJitter(ubo.accumulatedFrames, cfg.renderExtent, taa, cfg,
                                                  gpu.GetTLAS() != nullptr);
                Examples_UpdateCameraUBO(ubo, r, camera, cfg, jitter);
            };
            if (window)
            {
                updateCamera();
                auto frame = r->GetFrame();
                Examples_NewFrame(window, ctx);
                if (frame != r->GetFrame())
                    ++ubo.accumulatedFrames;
            }
            else
            {
                if (args["profile"] && !reference)
                    ProfileLookup(r,
                                  [&](uint32_t frame)
                                  {
                                      ubo.accumulatedFrames = frame;
                                      updateCamera();
                                  });
                uint32_t samples = frames;
                if (reference)
                    args("samples", 512) >> samples;
                samples = std::max(samples, 1u);
                ubo.accumulatedFrames = 0;
                while (ubo.accumulatedFrames < samples)
                {
                    updateCamera();
                    ubo.ptSamplesPerPixel = reference ? std::min(4u, samples - ubo.accumulatedFrames) : 1u;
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
        if (window)
            Examples_ShutdownImGui(ctx);
    }
} // namespace ProbeExample

int main(int argc, char** argv)
{
    using namespace ProbeExample;
    argh::parser args(argc, argv);
    String scene;
    args("scene", argc == 1 ? "rotunda" : "rooms") >> scene;
    if (scene != "rotunda" && scene != "rooms")
    {
        std::fprintf(stderr, "Use --scene=rotunda or --scene=rooms.\n");
        return 1;
    }
    bool headless = args.params().count("capture") || args["test"] || args["test-direct"] || args["test-blas-lod"] || args["profile"];
    bool showBricks = args["bricks"] || args.params().contains("brick-cut") || (!headless && scene == "rotunda");
    uint32_t mask = 7;
    float cut = 1.f;
    if (auto it = args.params().find("bricks"); it != args.params().end())
    {
        showBricks = it->second != "off";
        if (it->second == "base") mask = 1;
        else if (it->second == "l1") mask = 2;
        else if (it->second == "l2") mask = 4;
        else if (it->second != "all" && it->second != "off")
        {
            std::fprintf(stderr, "Use --bricks=all, base, l1, l2 or off.\n");
            return 1;
        }
    }
    if (!(args("brick-cut", 1.f) >> cut) || !(cut >= 0 && cut <= 1))
    {
        std::fprintf(stderr, "--brick-cut must be between 0 and 1.\n");
        return 1;
    }
    if (args["reference"] && showBricks)
    {
        std::fprintf(stderr, "The PT reference has no baked field. Use --bricks with the raster preview.\n");
        return 1;
    }
    SDL_Window* window = headless ? nullptr
                                  : SDL_CreateWindow(FOUNDATION_APPLICATION_TITLE("Baked diffuse probes"), 1280, 720,
                                                     Examples_SDLWindowFlagsVulkan);
    CHECK(headless || window);
    auto ctx = Examples_InitVulkan(window, argc, argv);
    if (args["test-direct"] || args["test-blas-lod"])
    {
        CHECK(ctx.device->GetCapabilities().raytracingInline);
        if (args["test-blas-lod"]) CheckStaticMeshLOD(ctx);
        else CheckDirect(ctx);
        Examples_DestroyVulkan(window, ctx);
        return 0;
    }
    if (args["test"])
    {
        CheckBrickLayout();
        CheckProbes(ctx);
    }
    GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, {});
    BrickOverlay wires{.visible = showBricks, .mask = mask, .cut = cut};
    DemoScene demo(gpu, args, scene == "rotunda");
    FProbeVolume volume;
    double seconds = 0;
    String error;
    if (!args["reference"])
        error = demo.PrepareProbes(ctx, args, volume, seconds);
    else if (!headless || !ctx.device->GetCapabilities().raytracingInline)
        error = "The PT reference requires --capture and inline ray tracing.";
    else
        demo.Commit();

    if (error.empty())
        Preview(ctx, window, demo, volume, wires, args, seconds);
    else
        std::fprintf(stderr, "%s\n", error.c_str());
    Examples_DestroyVulkan(window, ctx);
    return error.empty() ? 0 : 1;
}
