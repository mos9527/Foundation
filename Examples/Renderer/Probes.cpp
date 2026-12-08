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
        auto commit = [&](bool active, float sky = 1.f, float sunAngle = 0.f, bool mapped = false, float azimuth = 0.f,
                          float tilt = 0.f)
        {
            auto t = gpu.BeginScene(1, 1, 2, false, 0, active ? 1 : 0);
            if (active)
                t.probeVolumes[0] = handle;
            t.instances[0] = {.resourceIndex = box.index};
            t.materials[0] = {.baseColorFactor = {0, 0, 0, 1}};
            t.lights[0] = {.flags =
                               kGSLightTypeEnvironment | (mapped ? to_integer(GSLightFlagsBits::EnvironmentMap) : 0u),
                           .color = float3(1),
                           .power = sky,
                           .params = {azimuth, 0, 0, 0}};
            t.lights[1] = {.flags = kGSLightTypeDirectional,
                           .color = float3(1),
                           .power = 100,
                           .direction = {sin(radians(sunAngle)) * cos(tilt), -cos(radians(sunAngle)) * cos(tilt), sin(tilt)}};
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
        // Bake transport in the dark. The same field must reproduce a changing white sky.
        commit(false, 0);
        settings.relight = true;
        settings.sunHalfArc = 60;
        settings.visibility = true;
        settings.samples = 8192;
        settings.batchSize = 64;
        FProbeVolume transport;
        CHECK(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, settings, transport, error));
        CHECK(transport.transfer.size() == 8 && transport.sun.size() == 8 && transport.visibility[0].range > 0);
        CHECK(EncodeProbeVolume(transport, bytes) && DecodeProbeVolume(bytes, b));
        CHECK(gpu.Upload(b, handle) == GPUScene::Result::Ready);
        auto lit = commit(true, 2);
        CHECK(commit(true, 2).probeVolumes.offset == lit.probeVolumes.offset);
        CHECK(gpu.FreezeProbes(b) && b.transfer.empty() && b.sun.empty());
        CHECK(std::abs(unpackHalf1x16(b.probes[0].rgb[0]) - 2 * sqrt(4 * pi<float>())) < .01f);
        CHECK(commit(true, .5f).probeHash != lit.probeHash);
        // Known unit responses verify interpolation, projected bounce and frozen snapshots.
        for (int i = 0; i < 5; i++)
            transport.sun[0].response[i][0] = packHalf1x16(float(i) * .01f);
        commit(true, 0, 15);
        b = transport;
        CHECK(gpu.FreezeProbes(b) && abs(unpackHalf1x16(b.probes[0].rgb[0]) - 2.5f) < .004f);
        CHECK(!gpu.ProbeSunOutOfRange());
        auto checkProjected = [&](float degrees, float tilt, float expected)
        {
            auto projected = commit(true, 0, degrees, false, 0, tilt);
            CHECK(projected.probeSunOutOfRange && !projected.probeSunUnavailable);
            CHECK(commit(true, 0, degrees, false, 0, tilt).probeSunOutOfRange);
            b = transport;
            CHECK(gpu.FreezeProbes(b) && abs(unpackHalf1x16(b.probes[0].rgb[0]) - expected) < .004f);
        };
        checkProjected(85, 0, 4);
        checkProjected(-85, 0, 0);
        checkProjected(15, .4f, 2.5f);
        checkProjected(15, half_pi<float>(), 2);
        commit(false);
        gpu.Retire(handle);
        FTexture map(GLOBAL_ALLOC);
        map.Initialize(RHIResourceFormat::R32G32B32A32SignedFloat, RHITextureDimension::E2D, 64, 32);
        map.bytes.resize(map.GetSize());
        for (int i = 0; i < 64 * 32; i++)
            reinterpret_cast<float4*>(map.bytes.data())[i] = float4(float3(i % 64 < 32 ? .2f : 1.8f), 1.f);
        CHECK(gpu.UploadEnvironmentMap(map) == GPUScene::Result::Ready);
        gpu.Join();
        transport.sun.clear();
        commit(false, 1, 0, true);
        b = transport;
        CHECK(gpu.FreezeProbes(b));
        auto rotated = transport;
        commit(false, 1, 0, true, 180);
        CHECK(gpu.FreezeProbes(rotated));
        float mag = 0;
        for (int i : {6, 9})
        {
            float before = unpackHalf1x16(b.probes[0].rgb[i]);
            mag += abs(before);
            CHECK(abs(before + unpackHalf1x16(rotated.probes[0].rgb[i])) < .06f);
        }
        CHECK(mag > .5f);
        commit(false);
        settings.relight = settings.visibility = false;
        settings.sunHalfArc = 0;
        // Move all probes inside the black box. Nothing escapes or reflects.
        mask[0] = 1;
        settings.grid.lower = float3(-.2f);
        settings.grid.upper = float3(.2f);
        settings.samples = 65;
        CHECK(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, settings, b, error));
        for (auto& probe : b.probes)
            for (auto h : probe.rgb)
                CHECK(glm::unpackHalf1x16(h) == 0);
        settings.visibility = true;
        CHECK(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, settings, b, error));
        for (auto& v : b.visibility)
            CHECK(!v.range);
        b.cells[0] = 1;
        CHECK(!b.Valid());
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
    bool headless = capture != args.params().end() || args["test"] || args["profile"];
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
    float sky = 1, angle = 0;
    args("sky", 1.f) >> sky;
    args("sun", 0.f) >> angle;
    bool sun = args.params().find("sun") != args.params().end();
    auto commit = [&](float x)
    {
        auto t = gpu.BeginScene(9, 4, sun ? 3 : 2, false, 0, handle.IsValid() ? 1 : 0);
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
        t.lights[0] = {.flags = kGSLightTypeEnvironment, .color = {.12f, .15f, .2f}, .power = sky};
        if (sun)
            t.lights[2] = {.flags = kGSLightTypeDirectional | to_integer(GSLightFlagsBits::UseShadow),
                           .color = {1, .94f, .8f},
                           .power = 2,
                           .direction = {sin(radians(angle)), -.6f * cos(radians(angle)), -.8f * cos(radians(angle))}};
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
    settings.visibility = !args["uniform"];
    settings.adaptive = settings.visibility && !args["visibility-only"];
    settings.relight = args["relight"];
    settings.sunHalfArc = settings.relight && sun ? 60.f : 0.f;
    settings.filter = settings.visibility && !args["no-filter"];
    settings.adaptiveSampling = !settings.relight && !args["fixed"];
    args("samples", reference ? 512 : 4096) >> settings.samples;
    args("seed", 0) >> settings.seed;
    args("budget", 0) >> settings.maxProbes;
    uint64_t started = SDL_GetTicksNS();
    float authoredAngle = angle;
    if (settings.sunHalfArc && load == args.params().end())
    {
        angle = 0;
        commit(0);
        angle = authoredAngle;
    }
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
        if (error.empty())
        {
            size_t invalid = 0, moved = 0;
            for (auto& v : volume.visibility)
            {
                invalid += v.range == 0;
                moved += v.offset != float3(0);
            }
            std::fprintf(stderr, "Probe stats %zu probes, %zu bricks, %zu invalid, %zu moved, %zu bytes, %.3f s\n",
                         volume.probes.size(), volume.bricks.size(), invalid, moved, volume.StorageBytes(),
                         double(SDL_GetTicksNS() - started) * 1e-9);
            if (args["freeze"])
            {
                commit(0);
                if (!gpu.FreezeProbes(volume))
                    error = "Freezing sun transfer requires one directional light.";
            }
        }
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
    if (args["profile"] && !volume.transfer.empty())
    {
        float original = sky;
        auto start = SDL_GetTicksNS();
        for (int i = 0; i < 10; i++)
        {
            sky = original + .01f * (i + 1);
            commit(receiver);
        }
        std::fprintf(stderr, "Probe profile changing sky CPU commit %.3f ms\n",
                     double(SDL_GetTicksNS() - start) * 1e-7);
        sky = original;
        commit(receiver);
    }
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
            if (args["profile"] && !reference)
            {
                Vector<Renderer::DebugGraphNode> nodes(GLOBAL_ALLOC);
                Vector<Renderer::DebugGraphEdge> edges(GLOBAL_ALLOC);
                r->DbgGetGraph(nodes, edges);
                Vector<double> times(GLOBAL_ALLOC);
                for (int frame = 0; frame < 48; frame++)
                {
                    r->BeginExecute();
                    float ns = 0;
                    auto stamps = r->DbgProfilePassTiming(r->GetSync(), ns);
                    for (auto& node : nodes)
                    {
                        if (frame < 8 || !node.used || node.name != "Probe lighting" ||
                            2u * node.handle + 1 >= stamps.size())
                            continue;
                        auto a = stamps[node.handle * 2], b = stamps[node.handle * 2 + 1];
                        if (b > a)
                            times.push_back((b - a) * double(ns) * 1e-6);
                    }
                    r->ExecuteFrame();
                    r->EndExecute();
                }
                if (!times.empty())
                {
                    std::sort(times.begin(), times.end());
                    std::fprintf(stderr, "Probe profile GPU median %.4f ms (%zu frames)\n", times[times.size() / 2],
                                 times.size());
                }
            }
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
