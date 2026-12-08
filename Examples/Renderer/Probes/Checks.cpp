#define SDL_MAIN_HANDLED
#define FOUNDATION_EXAMPLES_IMPLEMENTATION
#include <Renderer/Rasterizer.hpp>
#include <Renderer/Rasterizer/ProbeBake.hpp>
#include <glm/gtc/packing.hpp>
#include "Example.hpp"

namespace ProbeExample
{
    // The camera looks straight at the +Z face. V(w) = .5 + .3*w.z becomes .7
    // after roughness-one filtering. Halfway through the blend to a static
    // (unoccluded) volume, the expected specular sky visibility is .85.
    static void CheckSkyVisibility(ExampleVulkanContext& ctx, GPUScene& gpu)
    {
        auto* r = ctx.renderer.get();
        RendererConfig cfg{.viewFlags = {}, .probeDebug = 6, .renderExtent = {64, 64}};
        RendererUBO ubo{};
        FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1)};
        RendererOutputs out;
        r->BeginSetup();
        auto resources = CreateGPUSceneRendererResources(r, &gpu);
        BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
        auto image = Examples_BuildTonemappingPass(r, &ubo, out, false);
        auto readback = Examples_ReadbackRGBA8(r, image, cfg.renderExtent);
        r->EndSetup();
        gpu.UpdateUBO(ubo);
        Examples_UpdateCameraUBO(ubo, r, camera, cfg);
        Examples_NewFrame(r);
        r->WaitForFrame();
        auto* pixels = r->DerefResource(readback).Get<RHIBuffer*>()->Map<unsigned char>();
        CHECK(std::abs(int(pixels[4 * (32 * 64 + 32)]) - 217) <= 2);
        CHECK(pixels[0] == 255);
        Examples_ResetRenderer(ctx);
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
        ProbeVolumeHandle detail;
        float blends[] = {.25f, 0};
        auto commit = [&](bool active, float sky = 1.f, float sunAngle = 0.f, bool mapped = false, float azimuth = 0.f,
                          float tilt = 0.f)
        {
            auto t = gpu.BeginScene(1, 1, 2, false, 0, active ? (detail.IsValid() ? 2 : 1) : 0);
            if (active)
            {
                t.probeVolumes[0] = handle;
                if (detail.IsValid())
                {
                    t.probeVolumes[1] = detail;
                    t.probeBlendDistances = blends;
                }
            }
            t.instances[0] = {.resourceIndex = box.index};
            t.materials[0] = {.baseColorFactor = {0, 0, 0, 1}, .roughnessFactor = 1};
            t.lights[0] = {.flags =
                               kGSLightTypeEnvironment | (mapped ? to_integer(GSLightFlagsBits::EnvironmentMap) : 0u),
                           .color = float3(1),
                           .power = sky,
                           .params = {azimuth, 0, 0, 0}};
            t.lights[1] = {
                .flags = kGSLightTypeDirectional,
                .color = float3(1),
                .power = 100,
                .direction = {sin(radians(sunAngle)) * cos(tilt), -cos(radians(sunAngle)) * cos(tilt), sin(tilt)}};
            return gpu.EndScene(t);
        };
        auto first = commit(true);
        CHECK(commit(true).probeVolumes.offset == first.probeVolumes.offset);
        CHECK(gpu.Upload(b, detail) == GPUScene::Result::Ready);
        auto pair = commit(true);
        CHECK(pair.probeVolumes.count == 2 && pair.probeHash != first.probeHash);
        blends[0] = .5f;
        CHECK(commit(true).probeHash != pair.probeHash);
        auto directional = a;
        directional.transfer.resize(8);
        for (auto& t : directional.transfer)
        {
            t.sky[0] = packHalf1x16(.5f * sqrt(4 * pi<float>()));
            t.sky[2] = packHalf1x16(.3f * sqrt(4 * pi<float>() / 3));
        }
        gpu.Retire(handle);
        CHECK(gpu.Upload(directional, handle) == GPUScene::Result::Ready);
        blends[0] = 1;
        commit(true);
        CheckSkyVisibility(ctx, gpu);
        gpu.Retire(detail);
        detail = {};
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
        CHECK(settings.precomputeRadianceTransfer);
        settings.precomputeRadianceTransfer = false; // Compare fixed SH against an unoccluded white sky.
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
        settings.precomputeRadianceTransfer = true;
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
        settings.precomputeRadianceTransfer = settings.visibility = false;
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

        // All eight invalid corners force subdivision, even without a lighting pilot.
        settings.adaptive = true;
        settings.subdivisionLevels = 2;
        settings.maxProbes = 512;
        CHECK(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, settings, b, error));
        CHECK(b.Valid() && b.children.size() == 27 && b.bricks.size() > 1 && b.probes.size() <= 512);
        CHECK(EncodeProbeVolume(b, bytes) && DecodeProbeVolume(bytes, b) && b.children.size() == 27);
        b.children[0] = 0; // Cannot reference a parent as a child.
        CHECK(!b.Valid());
        CHECK(gpu.Upload(a, handle) == GPUScene::Result::Ready);
        commit(true);
        gpu.Reset();
        CHECK(!gpu.GetProbeVolumeCount() && gpu.Query(handle) == GPUScene::Result::InvalidHandle);
        std::fprintf(stderr, "Probe bake checks passed\n");
    }

    void ProfileRelighting(Rooms& rooms)
    {
        float original = rooms.sky;
        auto start = SDL_GetTicksNS();
        for (int i = 0; i < 10; i++)
        {
            rooms.sky = original + .01f * (i + 1);
            rooms.Commit();
        }
        std::fprintf(stderr, "Probe profile changing sky CPU commit %.3f ms\n",
                     double(SDL_GetTicksNS() - start) * 1e-7);
        rooms.sky = original;
        rooms.Commit();
    }

    void ProfileLookup(Renderer* r)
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
                if (frame < 8 || !node.used || node.name != "Probe lighting" || 2u * node.handle + 1 >= stamps.size())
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
} // namespace ProbeExample
