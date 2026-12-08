// Bake the two rooms with --save=rooms.fapv, or use --load=rooms.fapv --no-rt.
// --capture=rooms.png runs offscreen. --test also checks the codec, GPUScene and bake estimator.
#include <Renderer/Rasterizer.hpp>
#include <Renderer/Rasterizer/ProbeBake.hpp>
#include <argh.h>
#include <glm/gtc/packing.hpp>
#include <stb_image_write.h>
#include "Examples.hpp"

namespace
{
    GeometryHandle Upload(GPUScene& gpu, FImportedMesh mesh)
    {
        mesh.Optimize();
        mesh.ClusterizeDAG();
        mesh.Quantize();
        GeometryHandle result;
        CHECK(gpu.Upload(mesh, result) == GPUScene::Result::Ready);
        return result;
    }

    void CheckProbes(ExampleVulkanContext& ctx)
    {
        GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, {});
        auto box = Upload(gpu, Examples_MakeBoxMesh(1));
        gpu.Join();
        FProbeVolume a;
        a.grid = {{-1, -1, -1}, {1, 1, 1}, {2, 2, 2}};
        a.probes.resize(8);
        for (auto& probe : a.probes)
            for (int i = 0; i < 3; ++i)
                probe.rgb[i] = glm::packHalf1x16(sqrt(4 * pi<float>()));
        Vector<unsigned char> bytes(GLOBAL_ALLOC);
        FProbeVolume b;
        auto invalid = a.grid;
        invalid.counts.x = ~0u;
        CHECK(!invalid.Size());
        invalid = a.grid;
        invalid.upper.y = invalid.lower.y;
        CHECK(!invalid.Size());
        CHECK(EncodeProbeVolume(a, bytes) && DecodeProbeVolume(bytes, b));
        bytes.back() ^= 1;
        CHECK(!DecodeProbeVolume(bytes, b) && b.Valid());
        CHECK(!DecodeProbeVolume({bytes.data(), 11}, b));
        ProbeVolumeHandle handle;
        CHECK(gpu.Upload(a, handle) == GPUScene::Result::Ready);
        auto commit = [&](bool active, float sky = 1.f)
        {
            auto t = gpu.BeginScene(1, 1, 2, false, 0, active ? 1 : 0);
            if (active)
                t.probeVolumes[0] = handle;
            t.instances[0] = {.resourceIndex = box.index};
            t.materials[0] = {.baseColorFactor = {0, 0, 0, 1}};
            t.lights[0] = {.flags = kGSLightTypeEnvironment, .color = float3(1), .power = sky};
            t.lights[1] = {.flags = kGSLightTypeDirectional, .color = float3(1), .power = 100, .direction = {0, -1, 0}};
            return gpu.EndScene(t);
        };
        auto first = commit(true);
        CHECK(commit(true).probeVolumes.offset == first.probeVolumes.offset);
        gpu.Retire(handle);
        CHECK(gpu.Query(handle) == GPUScene::Result::InvalidHandle);
        auto old = handle;
        CHECK(gpu.Upload(b, handle) == GPUScene::Result::Ready && handle != old);
        CHECK(commit(true).probeHash != first.probeHash);
        commit(false);
        gpu.Retire(handle);
        CHECK(!gpu.GetProbeVolumeCount());
        if (!ctx.device->GetCapabilities().raytracingInline)
            return;

        // Exclude the only mesh. A white environment must remain unit white even with a bright sun.
        uint32_t mask[] = {0};
        ProbeBakeSettings settings{.grid = a.grid, .samples = 1025, .contributors = mask};
        String error;
        ProbeBake job;
        CHECK(job.Begin(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, settings, error));
        CHECK(job.Advance(gpu, error) && job.Progress() > 0);
        job.Cancel();
        CHECK(!job.Active());
        CHECK(job.Begin(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, settings, error));
        CHECK(job.Advance(gpu, error));
        commit(false, .25f);
        CHECK(!job.Advance(gpu, error) && !job.Active() && !error.empty());
        commit(false);
        CHECK(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, settings, a, error));
        settings.batchSize = 37;
        CHECK(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, settings, b, error));
        for (size_t i = 0; i < a.probes.size(); ++i)
            for (int j = 0; j < 27; ++j)
            {
                float v = glm::unpackHalf1x16(a.probes[i].rgb[j]);
                CHECK(std::abs(v - (j < 3 ? sqrt(4 * pi<float>()) : 0.f)) < .025f);
                CHECK(std::abs(v - glm::unpackHalf1x16(b.probes[i].rgb[j])) < .002f);
            }
        // Move all probes inside the black box. Nothing escapes or reflects.
        mask[0] = 1;
        settings.grid.lower = float3(-.2f);
        settings.grid.upper = float3(.2f);
        settings.samples = 65;
        CHECK(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, settings, b, error));
        for (auto& probe : b.probes)
            for (auto h : probe.rgb)
                CHECK(glm::unpackHalf1x16(h) == 0);
        CHECK(gpu.Upload(a, handle) == GPUScene::Result::Ready);
        commit(true);
        gpu.Reset();
        CHECK(!gpu.GetProbeVolumeCount() && gpu.Query(handle) == GPUScene::Result::InvalidHandle);
        std::fprintf(stderr, "Probe bake checks passed\n");
    }
} // namespace

int main(int argc, char** argv)
{
    argh::parser args(argc, argv);
    auto capture = args.params().find("capture");
    auto load = args.params().find("load");
    auto save = args.params().find("save");
    bool reference = args["reference"];
    bool headless = capture != args.params().end() || args["test"];
    SDL_Window* window = headless ? nullptr
                                  : SDL_CreateWindow(FOUNDATION_APPLICATION_TITLE("Baked diffuse probes"), 1120, 640,
                                                     Examples_SDLWindowFlagsVulkan);
    CHECK(headless || window);
    auto ctx = Examples_InitVulkan(window, argc, argv);
    if (args["test"])
        CheckProbes(ctx);
    GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, {});
    auto box = Upload(gpu, Examples_MakeBoxMesh(1));
    auto ball = Upload(gpu, Examples_MakeSphereMesh(.48f));
    gpu.Join();
    ProbeVolumeHandle handle;
    auto commit = [&](float x)
    {
        auto t = gpu.BeginScene(9, 4, 2, false, 0, handle.IsValid() ? 1 : 0);
        if (handle.IsValid())
            t.probeVolumes[0] = handle;
        auto wall = [&](int i, float3 p, float3 scale, uint32_t m = 0)
        { t.instances[i] = {.transform = p, .scale = scale, .materialIndex = m, .resourceIndex = box.index}; };
        wall(0, {0, -.1f, 0}, {8, .2f, 4});
        wall(1, {0, 3.1f, 0}, {8, .2f, 4});
        wall(2, {0, 1.5f, -2.1f}, {8, 3, .2f});
        wall(3, {-4.1f, 1.5f, 0}, {.2f, 3, 4}, 1);
        wall(4, {4.1f, 1.5f, 0}, {.2f, 3, 4}, 2);
        wall(5, {0, 1.5f, -1.2f}, {.14f, 3, 1.6f});
        wall(6, {0, 2.65f, .8f}, {.14f, .7f, 2.4f});
        wall(7, {-2, 2.94f, 0}, {1.4f, .05f, 1.4f}, 3);
        t.instances[8] = {.transform = {x, .55f, .7f}, .resourceIndex = ball.index};
        float3 colors[] = {{.75f, .75f, .75f}, {.8f, .075f, .04f}, {.04f, .3f, .8f}, {1, 1, 1}};
        for (int i = 0; i < 4; ++i)
            t.materials[i] = {.baseColorFactor = float4(colors[i], 1),
                              .emissiveFactor = i == 3 ? float3(6, 4, 2) : float3(0),
                              .roughnessFactor = .9f,
                              .ior = 1.5f};
        t.lights[0] = {.flags = kGSLightTypeEnvironment, .color = {.12f, .15f, .2f}, .power = 1};
        t.lights[1] = {.flags = kGSLightTypePoint | to_integer(GSLightFlagsBits::UseShadow),
                       .color = {1, .85f, .6f},
                       .power = 3,
                       .position = {-2, 2.4f, 0}};
        gpu.EndScene(t);
    };
    commit(0);
    FProbeVolume volume;
    ProbeBakeSettings settings{.grid = {{-4.01f, -.01f, -2.01f}, {4.01f, 3.01f, 2.01f}, {16, 7, 10}}};
    uint32_t contributors[9] = {1, 1, 1, 1, 1, 1, 1, 1, 0};
    settings.contributors = contributors;
    args("samples", 1024) >> settings.samples;
    String error;
    if (reference)
    {
        if (!headless || !ctx.device->GetCapabilities().raytracingInline)
            error = "The PT reference requires --capture and inline ray tracing.";
    }
    else
    {
        if (load != args.params().end())
        {
            if (!LoadProbeVolume(load->second.c_str(), volume))
                error = Format("Invalid or unreadable probe file {}", load->second.c_str());
        }
        else if (!BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, settings, volume, error) &&
                 error.empty())
            error = "Probe bake failed.";
        if (error.empty() && save != args.params().end() && !SaveProbeVolume(save->second.c_str(), volume))
            error = Format("Could not save probes to {}", save->second.c_str());
        if (error.empty() && gpu.Upload(volume, handle) != GPUScene::Result::Ready)
            error = "Could not upload diffuse probes.";
    }
    if (!error.empty())
    {
        std::fprintf(stderr, "%s\n", error.c_str());
        Examples_DestroyVulkan(window, ctx);
        return 1;
    }
    float receiver = 0;
    args("receiver", 0.f) >> receiver;
    commit(std::clamp(receiver, -3.f, 3.f));
    ExampleInputState input;
    FExampleOrbitCamera camera{.center = {0, 1.45f, 0}, .radius = 8, .rot = quat(0, 0, 0, 1)};
    RendererUBO ubo{};
    ubo.ptMaxBounces = 4;
    ubo.adaptiveThreshold = 0;
    RendererConfig cfg{};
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
            camera.Update(input, float(now - previous) * 1e-9f);
            previous = now;
            commit(3 * std::sin(float(SDL_GetTicks()) * .001f));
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
            r->EndSetup();
            input.wantResizeOrRebuild = false;
        }
        gpu.UpdateUBO(ubo);
        Examples_UpdateCameraUBO(ubo, r, camera, cfg);
        if (window)
            Examples_NewFrame(window, ctx);
        else
        {
            const uint32_t samples = reference ? std::max(settings.samples, 1u) : 1u;
            while (ubo.accumulatedFrames < samples)
            {
                ubo.ptSamplesPerPixel = std::min(4u, samples - ubo.accumulatedFrames);
                Examples_NewFrame(r);
                ubo.accumulatedFrames += ubo.ptSamplesPerPixel;
            }
            r->WaitForFrame();
            auto* pixels = r->DerefResource(readback).Get<RHIBuffer*>()->Map<unsigned char>();
            if (capture != args.params().end())
                CHECK(stbi_write_png(capture->second.c_str(), cfg.renderExtent.x, cfg.renderExtent.y, 4, pixels, 0));
            break;
        }
    }
    Examples_DestroyVulkan(window, ctx);
    return 0;
}
