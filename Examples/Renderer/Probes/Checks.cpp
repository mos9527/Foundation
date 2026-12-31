#define SDL_MAIN_HANDLED
#define FOUNDATION_EXAMPLES_IMPLEMENTATION
#include <Math/Quantize.hpp>
#include <RenderCore/ImmediateContext.hpp>
#include <Renderer/Rasterizer.hpp>
#include <Renderer/Rasterizer/GTAO.hpp>
#include <Renderer/Rasterizer/LightmapBake.hpp>
#include <Renderer/Rasterizer/ProbeBake.hpp>
#include <Renderer/Rasterizer/ProbeFaces.hpp>
#include <Renderer/Rasterizer/TAA.hpp>
#if FOUNDATION_WITH_FSR
#include <Renderer/FSR.hpp>
#endif
#include <glm/gtc/packing.hpp>
#include "Example.hpp"
#include <chrono>
#include <limits>
#include <thread>

namespace ProbeExample
{
    struct ExpectedPixel { int x, y, value, channel{}; };

    // The camera looks straight at the cube's +Z face.
    static void CheckProbePixels(ExampleVulkanContext& ctx, GPUScene& gpu, std::initializer_list<ExpectedPixel> samples,
                                 uint32_t mode = 6, Span<const ExpectedPixel> extra = {}, bool exact = false, float ev = 0)
    {
        auto* r = ctx.renderer.get();
        RendererConfig cfg{.viewFlags = {}, .probeDebug = mode, .renderExtent = {64, 64}};
        cfg.probeExactVisibility = exact;
        RendererUBO ubo{};
        ubo.dbgProbeEV = ev;
        FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1)};
        RendererOutputs out;
        r->BeginSetup();
        auto resources = CreateGPUSceneRendererResources(r, &gpu);
        if (mode == 4)
            BuildGPUSceneUpdatePass(r, resources);
        BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
        auto image = Examples_BuildTonemappingPass(r, &ubo, out, false);
        auto readback = Examples_ReadbackRGBA8(r, image, cfg.renderExtent);
        r->EndSetup();
        gpu.UpdateUBO(ubo);
        Examples_UpdateCameraUBO(ubo, r, camera, cfg);
        Examples_NewFrame(r);
        r->WaitForFrame();
        auto* pixels = r->DerefResource(readback).Get<RHIBuffer*>()->Map<unsigned char>();
        auto check = [&](ExpectedPixel sample)
        {
            auto [x, y, expected, channel] = sample;
            int actual = pixels[4 * (y * 64 + x) + channel];
            CHECK_MSG(std::abs(actual - expected) <= 2, "Probe pixel ({}, {}) channel {}: {} vs {}", x, y, channel,
                      actual, expected);
        };
        for (auto sample : samples) check(sample);
        for (auto sample : extra) check(sample);
        if (mode == 6) CHECK(pixels[0] == 255);
        Examples_ResetRenderer(ctx);
    }

    static void CheckMaterialCulling(ExampleVulkanContext& ctx)
    {
        GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, {});
        // Each meshlet contains a front-facing and a back-facing triangle.
        FImportedMesh pair(GLOBAL_ALLOC);
        for (float x : {-.16f, .16f})
        {
            float3 n(0, 0, x < 0 ? 1.f : -1.f);
            for (float2 p : {float2(-.14f, -.16f), float2(.14f, -.16f), float2(0, .16f)})
                pair.vertices.push_back({.position = {x + p.x, p.y, 0}, .normal = n,
                                         .tangent = {1, 0, 0}, .bitangentSign = 1});
        }
        auto& indices = pair.lods.emplace_back(GLOBAL_ALLOC).indices;
        indices = {0, 1, 2, 3, 5, 4};
        Array<FDynamicVertex, 6> packed;
        for (size_t i = 0; i < packed.size(); ++i)
            packed[i] = FDynamicVertex::Pack(pair.vertices[i]);
        GeometryHandle dynamic;
        CHECK(gpu.Allocate(6, 6, dynamic) == GPUScene::Result::Ready);
        gpu.BeginDynamicUpdate();
        gpu.UpdateDynamicMeshCPU(dynamic, packed, indices);
        gpu.EndDynamicUpdate();
        auto rigid = Upload(gpu, std::move(pair));
        gpu.Join();

        auto t = gpu.BeginScene(6, 3, 1, false);
        constexpr GSCullMode modes[] = {GSCullMode::Back, GSCullMode::None, GSCullMode::Front};
        for (uint32_t i = 0; i < 3; ++i)
        {
            t.materials[i] = {.baseColorFactor = {1, 0, 0, 1}, .cullMode = modes[i]};
            for (uint32_t j = 0; j < 2; ++j)
                t.instances[i * 2 + j] = {.transform = {j ? .4f : -.4f, .5f - .5f * i, 0},
                                          .materialIndex = i, .resourceIndex = j ? dynamic.index : rigid.index};
        }
        t.lights[0] = {.flags = kGSLightTypeEnvironment};
        gpu.EndScene(t);
        for (bool enabled : {true, false})
        {
            auto* r = ctx.renderer.get();
            RendererConfig cfg{.viewFlags = ViewFlagsBits::BaseColor, .renderExtent = {64, 64}};
            if (!enabled)
                cfg.cullFlags = CullFlagsBits::Frustum;
            RendererUBO ubo{};
            FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1)};
            RendererOutputs out;
            r->BeginSetup();
            auto resources = CreateGPUSceneRendererResources(r, &gpu);
            BuildGPUSceneUpdatePass(r, resources);
            BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
            auto colors = Examples_ReadbackRGBA8(r, out.baseColorRoughness, cfg.renderExtent);
            auto normals = Examples_ReadbackColor(r, out.normalMetallic, cfg.renderExtent, 4);
            r->EndSetup();
            gpu.UpdateUBO(ubo);
            Examples_UpdateCameraUBO(ubo, r, camera, cfg);
            Examples_NewFrame(r);
            r->WaitForFrame();
            auto* rgb = r->DerefResource(colors).Get<RHIBuffer*>()->Map<uint8_t>();
            auto* oct = r->DerefResource(normals).Get<RHIBuffer*>()->Map<uint32_t>();
            for (int center : {16, 47})
            {
                for (int x : {center - 6, center + 6})
                {
                    bool front = x < center;
                    CHECK(rgb[4 * (13 * 64 + x)] == ((!enabled || front) ? 255 : 0));
                    CHECK(rgb[4 * (32 * 64 + x)] == 255);
                    CHECK(rgb[4 * (51 * 64 + x)] == ((!enabled || !front) ? 255 : 0));
                    // Both sides of the double-sided row should shade toward +Z.
                    uint32_t n = oct[32 * 64 + x];
                    CHECK(std::abs(int(n & 1023) - 512) <= 2 && std::abs(int((n >> 10) & 1023) - 512) <= 2);
                }
            }
            Examples_ResetRenderer(ctx);
        }
        std::fprintf(stderr, "Material face culling checks passed\n");
    }

    static void CheckVisibilityResolve(ExampleVulkanContext& ctx)
    {
        GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, {});
        auto plane = Upload(gpu, Examples_MakePlaneMesh(1));
        gpu.Join();
        auto commit = [&](int frame, float discardAlpha = -1.f)
        {
            auto scene = gpu.BeginScene(5, 5, 1, false);
            scene.lights[0] = {.flags = kGSLightTypeEnvironment};
            auto panel = [&](uint32_t i, float x, float z, float size, float4 color)
            {
                scene.instances[i] = {.transform = {x, 0, z}, .rotation = angleAxis(half_pi<float>(), float3(1, 0, 0)),
                                      .scale = float3(size), .materialIndex = i, .resourceIndex = plane.index};
                scene.materials[i] = {.baseColorFactor = color};
            };
            // Frame zero fills previous Hi-Z. On frame one only the left pair passes early culling.
            // Both right-hand draws then overwrite slot zero in their respective compacted ranges.
            panel(0, -.4f, .8f, .4f, {1, 0, 0, 1});
            panel(1, -.4f, .85f, .4f, {0, 0, 1, frame == 2 ? 0.f : .5f});
            panel(2, .66f, 0, .66f, {0, 1, 0, 1});
            panel(3, .66f, .05f, .66f, {0, 0, 1, frame == 2 ? 1.f : .5f});
            if (discardAlpha >= 0)
                for (auto i : {1, 3})
                {
                    scene.materials[i].alphaMode = GSAlphaMode::Discard;
                    scene.materials[i].baseColorFactor.w = discardAlpha;
                    scene.materials[i].unlit = 1;
                }
            for (auto i : {2, 3})
            {
                scene.instances[i].scale.x *= -1;
                scene.materials[i].cullMode = GSCullMode::None;
            }
            panel(4, frame ? 10.f : 0.f, .45f, 5, {1, 1, 1, 1});
            if (frame == 3)
            {
                // Forward layers do not belong to the default visibility inspection.
                panel(4, 0, 1.25f, 5, {1, 1, 1, .5f});
                scene.materials[4].alphaMode = GSAlphaMode::Blended;
            }
            gpu.EndScene(scene);
        };
        commit(0);
        auto* r = ctx.renderer.get();
        RendererConfig cfg{.viewFlags = ViewFlagsBits::BaseColor, .renderExtent = {129, 97}};
        RendererUBO ubo{};
        FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1), .fovY = 2 * std::atan(.5f)};
        RendererOutputs out;
        r->BeginSetup();
        auto resources = CreateGPUSceneRendererResources(r, &gpu);
        BuildGPUSceneUpdatePass(r, resources);
        BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
        auto colors = Examples_ReadbackRGBA8(r, out.baseColorRoughness, cfg.renderExtent);
        auto normals = Examples_ReadbackColor(r, out.normalMetallic, cfg.renderExtent, 4);
        auto ids = Examples_ReadbackColor(r, out.instanceID, cfg.renderExtent, 4);
        r->EndSetup();
        Vector<uint32_t> winners(129 * 97, GLOBAL_ALLOC);
        // Refill Hi-Z before each cutoff check to exercise the early and late masked lists.
        struct Step { int frame; float discardAlpha{-1.f}; };
        constexpr Step steps[]{{0}, {1}, {2}, {0}, {1, .499f}, {0}, {1, .5f}, {0}, {1, .501f}};
        for (uint32_t step = 0; step < std::size(steps); ++step)
        {
            auto [frame, alpha] = steps[step];
            if (step) commit(frame, alpha);
            gpu.UpdateUBO(ubo);
            Examples_UpdateCameraUBO(ubo, r, camera, cfg);
            Examples_NewFrame(r);
            r->WaitForFrame();
            auto* id = r->DerefResource(ids).Get<RHIBuffer*>()->Map<uint32_t>();
            auto* rgb = r->DerefResource(colors).Get<RHIBuffer*>()->Map<uint8_t>();
            auto* packed = r->DerefResource(normals).Get<RHIBuffer*>()->Map<uint32_t>();
            CHECK(id[96 * 129 + 128] == (frame ? UINT32_MAX : 4u));
            if (!frame) continue;
            if (step == 1) std::copy_n(id, winners.size(), winners.data());
            for (uint32_t side : {0u, 1u})
            {
                uint32_t covered = 0;
                for (int y = 40; y < 56; ++y)
                    for (int x = 24; x < 40; ++x)
                    {
                        auto pixel = y * 129 + x + 64 * side;
                        CHECK(id[pixel] / 2 == side);
                        bool front = id[pixel] & 1;
                        CHECK(rgb[4 * pixel + (front ? 2 : side)] == 255);
                        CHECK((packed[pixel] >> 30) == (front && step == 1 ? 2u : 0u));
                        covered += front;
                    }
                if (alpha >= 0)
                {
                    CHECK(covered == (alpha >= .5f ? 256u : 0u));
                }
                else
                {
                    CHECK(frame == 1 ? covered > 64 && covered < 192 : covered == 256 * side);
                }
            }
        }
        Examples_ResetRenderer(ctx);
        std::fprintf(stderr, "Visibility resolve: early/late IDs, stochastic and discard coverage and reactive bits passed\n");

        commit(3);
        r = ctx.renderer.get();
        cfg.viewFlags = ViewFlagsBits::VisibilityBuffer;
        r->BeginSetup();
        auto debugResources = CreateGPUSceneRendererResources(r, &gpu);
        BuildGPUSceneUpdatePass(r, debugResources);
        BuildRasterRenderGraph(r, &ubo, debugResources, cfg, out, {});
        CHECK(out.debugOutput != kInvalidHandle && out.normalMetallic == kInvalidHandle);
        colors = Examples_ReadbackRGBA8(r, out.debugOutput, cfg.renderExtent);
        ids = Examples_ReadbackColor(r, out.instanceID, cfg.renderExtent, 4);
        r->EndSetup();
        // Switch channels without rebuilding. The two triangles of each panel must have
        // distinct triangle colors but a single instance color, even through masked holes.
        for (uint32_t mode = 0; mode < 5; ++mode)
        {
            ubo.visibilityDebug = mode;
            gpu.UpdateUBO(ubo);
            Examples_UpdateCameraUBO(ubo, r, camera, cfg);
            Examples_NewFrame(r);
            r->WaitForFrame();
            auto* id = r->DerefResource(ids).Get<RHIBuffer*>()->Map<uint32_t>();
            auto* rgba = r->DerefResource(colors).Get<RHIBuffer*>()->Map<uint32_t>();
            uint32_t first[4]{}, second[4]{};
            for (size_t p = 0; p < winners.size(); ++p)
            {
                uint32_t i = id[p], rgb = rgba[p] & 0xffffff;
                CHECK(i == winners[p]);
                if (i == UINT32_MAX) { CHECK(rgb == 0); continue; }
                CHECK(i < 4);
                uint32_t red = rgb & 255, green = (rgb >> 8) & 255, blue = rgb >> 16;
                if (mode <= 1)
                {
                    CHECK(rgb != 0);
                    if (!first[i]) first[i] = rgb;
                    if (first[i] != rgb && !second[i]) second[i] = rgb;
                    CHECK(rgb == first[i] || rgb == second[i]);
                }
                else if (mode == 2)
                {
                    CHECK(red + green + blue >= 254 && red + green + blue <= 256);
                }
                else if (mode == 3)
                {
                    CHECK(i < 2 ? green > red : red > green);
                }
                else
                {
                    CHECK(rgb == (i % 2 ? 0xaaaaaau : 0u));
                }
            }
            if (mode <= 1)
                for (int i = 0; i < 4; ++i)
                    CHECK(first[i] && first[i] != first[(i + 1) % 4] && bool(second[i]) == (mode == 0));
        }
        Examples_ResetRenderer(ctx);
        std::fprintf(stderr, "VBuffer debug channels, coverage and picking checks passed\n");
    }

    static void CheckVisibilityLightmap(ExampleVulkanContext& ctx)
    {
        GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, {});
        auto original = Upload(gpu, Examples_MakeBoxMesh(.25f));
        auto mesh = Examples_MakePlaneMesh(1);
        for (auto& v : mesh.vertices)
            mesh.uv1.push_back(glm::packUnorm2x16(v.uv));
        auto variant = Upload(gpu, std::move(mesh));
        gpu.Join();
        GSLightmapBinding rows[2]{};
        uint32_t type;
        GSInstanceFlags flags;
        gpu.ResolveGeometry(variant, rows[0].primitiveOffset, type, flags);
        rows[1].primitiveOffset = rows[0].primitiveOffset;
        auto scene = gpu.BeginScene(2, 1, 1, false);
        scene.lights[0] = {.flags = kGSLightTypeEnvironment};
        scene.materials[0] = {.baseColorFactor = float4(1), .cullMode = GSCullMode::None};
        for (uint32_t i = 0; i < 2; ++i)
        {
            rows[i].scaleOffset = {.5f, .5f, .5f * i, 0};
            scene.instances[i] = {.transform = {i ? .5f : -.5f, 0, 0},
                                  .rotation = angleAxis(half_pi<float>(), float3(1, 0, 0)),
                                  .scale = {i ? -1.f : 1.f, 1, 1}, .resourceIndex = original.index,
                                  .type = to_integer(GSInstanceFlagsBits::LightmapReceiver)};
        }
        gpu.EndScene(scene);
        // Distinct colors in a shared 2x2 atlas. Each panel center must sample exactly its own texel.
        struct Pixel { FLightmapTexel sh; uint32_t unlit; };
        Pixel atlas[4]{};
        atlas[0].unlit = quantizeRGB9E5({1, 0, 0});
        atlas[1].unlit = quantizeRGB9E5({0, 1, 0});
        auto upload = [&](auto& data)
        {
            return ImmediateCreateBuffer(ctx.device.Get(),
                {.usage = RHIBufferUsageBits::DeviceAddress | RHIBufferUsageBits::TransferDestination, .size = sizeof(data)},
                data, sizeof(data));
        };
        auto bindings = upload(rows), pixels = upload(atlas);
        RendererConfig cfg{.viewFlags = ViewFlagsBits::RasterLightmap | ViewFlagsBits::LightmapUnlit,
                           .temporalReconstruction = true, .renderExtent = {128, 128}};
        RendererUBO ubo{};
        ubo.lightmapSize = 2;
        ubo.lightmapBindingsLo = uint32_t(bindings->GetBufferAddress());
        ubo.lightmapBindingsHi = uint32_t(bindings->GetBufferAddress() >> 32);
        ubo.lightmapTexelsLo = uint32_t(pixels->GetBufferAddress());
        ubo.lightmapTexelsHi = uint32_t(pixels->GetBufferAddress() >> 32);
        FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1), .fovY = 2 * std::atan(.5f)};
        RendererOutputs out;
        auto* r = ctx.renderer.get();
        r->BeginSetup();
        auto resources = CreateGPUSceneRendererResources(r, &gpu);
        BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
        auto color = Examples_ReadbackColor(r, out.diffuse, cfg.renderExtent, 8);
        auto normals = Examples_ReadbackColor(r, out.normalMetallic, cfg.renderExtent, 4);
        r->EndSetup();
        gpu.UpdateUBO(ubo);
        Examples_UpdateCameraUBO(ubo, r, camera, cfg);
        Examples_NewFrame(r);
        r->WaitForFrame();
        auto* rgb = r->DerefResource(color).Get<RHIBuffer*>()->Map<uint16_t>();
        auto* oct = r->DerefResource(normals).Get<RHIBuffer*>()->Map<uint32_t>();
        for (int i : {0, 1})
        {
            auto center = 64 * 128 + 32 + i * 64;
            CHECK(glm::unpackHalf1x16(rgb[4 * center + i]) > .95f);
            CHECK(glm::unpackHalf1x16(rgb[4 * center + 1 - i]) < .03f);
            // Mirroring X reverses winding but leaves the interpolated +Z normal unchanged.
            // The back face of this two-sided panel therefore encodes -Z (an octahedron corner).
            for (int shift : {0, 10})
            {
                int channel = (oct[center] >> shift) & 1023;
                CHECK_MSG(i ? std::abs(channel - 512) >= 509 : std::abs(channel - 512) <= 2,
                          "Panel {} octahedral normal channel {} = {}", i, shift / 10, channel);
            }
        }
        Examples_ResetRenderer(ctx);
        std::fprintf(stderr, "Visibility lightmap variant, UV1 and mirrored facing checks passed\n");
    }

    static void CheckImplicitMeshlets(ExampleVulkanContext& ctx)
    {
        GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, {});
        auto box = Upload(gpu, Examples_MakeBoxMesh(1));
        gpu.Join();
        // The last triangle in a full group needs lanes to emit a second vertex. The tail
        // triangle is the only primitive in the next 64-meshlet task. All other indices degenerate.
        Array<uint32_t, 64 * 96 + 3> indices{};
        Array<FDynamicVertex, 6> vertices;
        auto vertex = [](float x, float y)
        {
            return FDynamicVertex::Pack({.position = {x, y, 0}, .normal = {0, 0, 1}, .tangent = {1, 0, 0}, .bitangentSign = 1});
        };
        for (uint32_t i = 0; i < 2; ++i)
        {
            float x = i ? .5f : -.5f;
            vertices[3 * i] = vertex(x + .2f, -.3f);
            vertices[3 * i + 1] = vertex(x - .2f, -.3f);
            vertices[3 * i + 2] = vertex(x, .3f);
            for (uint32_t j = 0; j < 3; ++j)
                indices[(i ? 64 * 96 : 93) + j] = 3 * i + j;
        }
        // Object-space values outside FP16 must survive the dynamic upload and vertex fetch.
        constexpr float offset = 70000.f;
        for (auto& v : vertices)
            v.position.x += offset;
        GeometryHandle mesh;
        CHECK(gpu.Allocate(vertices.size(), indices.size(), mesh) == GPUScene::Result::Ready);
        gpu.BeginDynamicUpdate();
        gpu.UpdateDynamicMeshCPU(mesh, vertices, indices);
        gpu.EndDynamicUpdate();
        auto t = gpu.BeginScene(2, 2, 1, false);
        t.instances[0] = {.scale = float3(.25f), .resourceIndex = box.index};
        t.instances[1] = {.transform = {-offset, 0, 0}, .materialIndex = 1, .resourceIndex = mesh.index};
        t.materials[0] = {.baseColorFactor = {0, 1, 0, 1}};
        t.materials[1] = {.baseColorFactor = {1, 0, 0, 1}};
        t.lights[0] = {.flags = kGSLightTypeEnvironment};
        gpu.EndScene(t);

        auto* r = ctx.renderer.get();
        RendererConfig cfg{.viewFlags = ViewFlagsBits::BaseColor, .renderExtent = {64, 64}};
        RendererUBO ubo{};
        FExampleOrbitCamera camera{.radius = 2};
        RendererOutputs out;
        r->BeginSetup();
        auto resources = CreateGPUSceneRendererResources(r, &gpu);
        BuildGPUSceneUpdatePass(r, resources);
        BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
        auto readback = Examples_ReadbackRGBA8(r, out.baseColorRoughness, cfg.renderExtent);
        r->EndSetup();
        for (int frame = 0; frame < 3; ++frame)
        {
            if (frame == 1)
            {
                // Change only the IB, then only the VB on the next frame.
                indices[95] = 0;
                gpu.BeginDynamicUpdate();
                gpu.UpdateDynamicMeshCPU(mesh, {}, indices);
                gpu.EndDynamicUpdate();
            }
            if (frame == 2)
            {
                vertices[5] = vertices[3];
                gpu.BeginDynamicUpdate();
                gpu.UpdateDynamicMeshCPU(mesh, vertices);
                gpu.EndDynamicUpdate();
            }
            gpu.UpdateUBO(ubo);
            Examples_UpdateCameraUBO(ubo, r, camera, cfg);
            Examples_NewFrame(r);
            r->WaitForFrame();
            auto* pixels = r->DerefResource(readback).Get<RHIBuffer*>()->Map<uint8_t>();
            auto pixel = [&](int x, int c) { return pixels[4 * (32 * 64 + x) + c]; };
            CHECK(pixel(32, 1) == 255);
            CHECK(pixel(13, 0) == (frame == 0 ? 255 : 0));
            CHECK(pixel(51, 0) == (frame < 2 ? 255 : 0));
        }
        Examples_ResetRenderer(ctx);
        std::fprintf(stderr, "Static DAG and dynamic implicit meshlet checks passed\n");
    }

    static void CheckProbeAtlas(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box)
    {
        // The cube face is halfway between Z layers 3 and 4, inside the second
        // coarse tile. Layer 3 is duplicated at the boundary of the two tiles.
        FProbeVolume v;
        v.grid = {{-1, -1, -3}, {1, 1, 3}, {2, 2, 7}};
        v.probes.resize(v.grid.Size());
        float3 l1(-.5f, .5f, 0), l2(.25f, -.25f, -.5f);
        for (uint32_t i = 0; i < v.probes.size(); ++i)
        {
            auto& sh = v.probes[i];
            for (int c = 0; c < 3; ++c)
            {
                sh.rgb[c] = packHalf1x16(i / 4 == 3 ? 1.f : 3.f);
                sh.rgb[6 + c] = packHalf1x16(l1[c]); // Y(1,0)
                sh.rgb[18 + c] = packHalf1x16(l2[c]); // Y(2,0)
                if (i < 4) sh.rgb[3 + c] = packHalf1x16(32.f); // Bright outer layer in tile zero.
            }
        }
        TextureHandle normalMap;
        auto check = [&](float3 light, bool exact = false, float ev = 0, uint32_t mode = 4)
        {
            ProbeVolumeHandle h;
            CHECK(v.SetFullCoverage());
            if (!v.validity.empty())
                v.samplePositions.resize(v.probes.size(), float3(0, 0, 1));
            CHECK(v.FinalizeSampling());
            CHECK(gpu.Upload(v, h) == GPUScene::Result::Ready);
            auto t = gpu.BeginScene(1, 1, 1);
            t.probeField = h;
            t.instances[0] = {.resourceIndex = box.index};
            t.materials[0] = {.normalTexture = normalMap.index, .baseColorFactor = float4(1)};
            t.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
            gpu.EndScene(t);
            light *= std::exp2(ev);
            auto code = [&](int c) { return int(std::round(255.f * std::pow(light[c] / (1.f + light[c]), 1.f / 2.2f))); };
            CheckProbePixels(ctx, gpu, {{32, 32, code(0)}, {32, 32, code(1), 1}, {32, 32, code(2), 2}}, mode, {}, exact, ev);
            gpu.Retire(h);
        };
        check(float3(2 * .28209479f) + .48860251f * l1 + .63078313f * l2);

        // A bright probe outside the footprint must not quantize away the dim
        // signed lobes at the shared face. Sample both copies of that face.
        for (uint32_t i = 0; i < v.probes.size(); ++i)
        {
            auto& sh = v.probes[i];
            for (int c = 0; c < 3; ++c)
            {
                sh.rgb[c] = packHalf1x16(2.f / 256);
                sh.rgb[6 + c] = packHalf1x16(l1[c] / 256);
                sh.rgb[18 + c] = packHalf1x16(l2[c] / 256);
                if (i < 4) sh.rgb[12 + c] = packHalf1x16(-16.f);
            }
        }
        float3 dim = (float3(2 * .28209479f) + .48860251f * l1 + .63078313f * l2) / 256.f;
        check(dim, false, 8);
        v.grid.lower.z += 1;
        v.grid.upper.z += 1;
        check(dim, false, 8);
        check(dim, false, 7, 5);

        // At 4.93 m spacing the +Z face lies on the shared layer of tiles 2
        // and 3. Rounding to either cell must still sample green layer 9.
        v = {};
        v.grid = {{-1, -1, -43.869995f}, {1, 1, 74.449997f}, {2, 2, 25}};
        v.probes.resize(v.grid.Size());
        for (uint32_t i = 0; i < v.probes.size(); ++i)
            v.probes[i].rgb[i / 4 == 9 ? 1 : 0] = packHalf1x16(1.f);
        check(float3(0, .28209479f, 0));

        // A child brick in the central subcell replaces the coarse and parent
        // coefficients. The other 26 subcells stay at the first refinement level.
        v = {};
        v.grid = {{-2, -2, -1.5f}, {2, 2, 2.5f}, {2, 2, 2}};
        v.bakeOptions = FProbeVolume::AdaptiveLayout | FProbeVolume::SecondLevel;
        v.probes.resize(9);
        v.validity = {0x1ffu};
        v.cells = {0};
        v.children.resize(27, ~0u);
        v.children[13] = 1;
        v.bricks.resize(2);
        std::fill_n(v.bricks[1].index, 64, 8u);
        for (int c = 0; c < 3; ++c)
            v.probes[8].rgb[c] = packHalf1x16(float(1 << c));
        v.cellVisibility.resize(1 + 2 * 27);
        v.cellVisibility[1 + 27 + 13].fill(255); // Only the central cell in the child brick has support.
        check(.28209479f * float3(1, 2, 4));
        CHECK(v.brickNeighbors[0] == 0); // Outer boundaries never fade.
        CHECK(v.brickNeighbors[1] == ((1u << 27) - 1u - (1u << 13))); // All 26 neighbors are missing.
        v.cellVisibility[1 + 27 + 13].fill(0);
        check(float3(0));
        if (ctx.device->GetCapabilities().raytracingInline)
        {
            // All child corners share probe 8. Moving only its ray endpoint into
            // the cube must block the entire child, even with empty baked masks.
            check(.28209479f * float3(1, 2, 4), true);
            v.samplePositions[8] = float3(0);
            check(float3(0), true);
        }

        // Red base, green 3x, blue 9x. After the .065 / 3 bias the cube face is
        // 1/6 m into the refined cell. The two fades give fractions (25,1,1)/27.
        v = {};
        v.grid = {{-1.5f, -1.5f, -2.645f}, {1.5f, 1.5f, 3.355f}, {2, 2, 3}};
        v.bakeOptions = FProbeVolume::AdaptiveLayout | FProbeVolume::SecondLevel;
        v.probes.resize(14);
        v.validity = {0x3fffu};
        v.cells = {~0u, 0};
        v.children.resize(27, ~0u);
        v.children[4] = 1;
        v.bricks.resize(2);
        for (uint32_t i = 0; i < 12; ++i)
            v.probes[i].rgb[0] = packHalf1x16(1.f);
        for (uint32_t i = 0; i < 2; ++i)
        {
            std::fill_n(v.bricks[i].index, 64, 12 + i);
            v.probes[12 + i].rgb[1 + i] = packHalf1x16(1.f);
        }
        v.cellVisibility.resize(2 + 2 * 27);
        v.cellVisibility[1].fill(0xf0); // Surviving Z weights are 1/18, 1/6 and 1.
        v.cellVisibility[2 + 4].fill(0xf0);
        v.cellVisibility[2 + 27 + 4].fill(255);
        check(.28209479f * float3(25, 3, 18) / 46.f);
        v.cellVisibility[1].fill(0); // A missing base must not darken the two finer levels.
        check(.28209479f * float3(0, 3, 18) / 21.f);
        v.cellVisibility[2 + 4].fill(0);
        check(.28209479f * float3(0, 0, 1));
        if (ctx.device->GetCapabilities().raytracingInline)
        {
            // Block only the lower base corners. Both refined levels are fully visible.
            std::fill_n(v.samplePositions.begin(), 8, float3(0));
            check(.28209479f * float3(25, 18, 18) / 61.f, true);
        }

        // The normal bias takes the face to the upper Z bound. Only the last layer has weight.
        v = {};
        v.grid = {{-1, -1, -.5f}, {1, 1, .51f}, {2, 2, 2}};
        v.cells = {~0u};
        v.probes.resize(8);
        v.validity = {0x0fu}; // A nonzero mask with no surviving weight.
        for (auto& probe : v.probes)
            std::fill_n(probe.rgb, 3, packHalf1x16(4.f));
        check(float3(0));
        v.validity[0] = 0xf0u;
        check(float3(4 * .28209479f));
        if (ctx.device->GetCapabilities().raytracingInline)
        {
            // Classified grids without octants use the same final endpoints.
            std::fill_n(v.samplePositions.begin() + 4, 4, float3(0));
            check(float3(0), true);
            check(float3(4 * .28209479f));
            std::fill_n(v.samplePositions.begin() + 4, 4, float3(0, 0, 1));
        }
        v.cellVisibility.resize(1);
        v.cellVisibility[0].fill(0);
        check(float3(0));
        if (ctx.device->GetCapabilities().raytracingInline)
            check(float3(4 * .28209479f), true); // Live visibility ignores the empty baked octants.
        v.validity[0] |= 1u << 8;
        CHECK(!v.Valid()); // Tail bits in the final validity word are reserved.

        // The +Z face at fractional Z=.34 is in the low half even after bias. Its octant
        // center at .25 is behind the face. Use the front mask, keeping f=.405.
        v = {};
        v.grid = {{-1, -1, .16f}, {1, 1, 1.16f}, {2, 2, 2}};
        v.cells = {~0u};
        v.validity = {255u};
        v.probes.resize(8);
        for (uint32_t i = 4; i < 8; ++i)
            std::fill_n(v.probes[i].rgb, 3, packHalf1x16(4.f));
        // A nonempty back mask would pull the centroid down if it entered the filter.
        v.cellVisibility.push_back({0x0f, 0x0f, 0x0f, 0x0f, 255, 255, 255, 255});
        check(float3(.405f * 4 * .28209479f));

        // The same world normal points toward decreasing local X after rotation.
        v.grid = {{-1.16f, -1, -1}, {-.16f, 1, 1}, {2, 2, 2},
                  mat3(float3(0, 0, -1), float3(0, 1, 0), float3(1, 0, 0))};
        v.cellVisibility[0] = {0x55, 0, 0x55, 0, 0x55, 0, 0x55, 0};
        for (uint32_t i = 0; i < 8; ++i)
            std::fill_n(v.probes[i].rgb, 3, packHalf1x16(i & 1 ? 0.f : 4.f));
        check(float3(4 * .28209479f));

        // The next octant crosses a coarse atlas tile. Only the shared face
        // (Z layer 3) should contribute, even with a fully open mask.
        v = {};
        v.grid = {{-1, -1, -2.34f}, {1, 1, 1.66f}, {2, 2, 5}};
        v.cells.resize(4, ~0u);
        v.validity = {(1u << 20) - 1};
        v.probes.resize(20);
        for (uint32_t i = 12; i < 16; ++i)
            std::fill_n(v.probes[i].rgb, 3, packHalf1x16(4.f));
        v.cellVisibility.resize(4);
        v.cellVisibility[3] = {255, 255, 255, 255, 0, 0, 0, 0};
        check(float3(4 * .28209479f));

        // The mapped normal (.6, 0, .8) keeps the center in front but puts all local probes behind.
        FTexture tilted(GLOBAL_ALLOC);
        tilted.Initialize(RHIResourceFormat::R8G8B8A8Unorm, RHITextureDimension::E2D, 1, 1);
        tilted.bytes = {204, 128, 230, 255};
        CHECK(gpu.Upload(tilted, normalMap) == GPUScene::Result::Ready);
        CHECK(gpu.BeginTextureFrame());
        v.cellVisibility[2].fill(0x0f);
        for (uint32_t i = 12; i < 16; ++i)
            v.probes[i].rgb[10] = packHalf1x16(1.f); // Green +X lobe.
        check(float3(0)); // The full shared face straddles the receiver plane.
        v.cellVisibility[3].fill(0x02);
        check(float3(0)); // One front corner has insufficient weight.
        v.cellVisibility[3].fill(0x0a); // Both +X corners are in front.
        float3 mappedLight = float3(4 * .28209479f) + float3(0, .6f * .48860251f, 0);
        check(mappedLight);
        v.cellVisibility[2].fill(0x0c);
        check(mappedLight); // Partial opposite face.
        v.grid.upper.x = 1.5f;
        check(float3(0)); // One local probe now contributes from in front.

        // A closer +Z face straddles the plane; the tangential -Y recovery must still work.
        v = {};
        v.grid = {{-1, -1.2f, -.34f}, {1, .8f, 1.66f}, {2, 3, 3}};
        v.cells.resize(4, ~0u);
        v.validity = {(1u << 18) - 1};
        v.probes.resize(18);
        std::fill_n(v.probes[9].rgb, 3, packHalf1x16(4.f));
        v.cellVisibility.resize(4);
        v.cellVisibility[0].fill(0x80);
        v.cellVisibility[1].fill(0x0c);
        v.cellVisibility[3].fill(0x0f);
        check(float3(4 * .28209479f));
        gpu.Retire(Vector<GeometryHandle>(GLOBAL_ALLOC), Vector<TextureHandle>({normalMap}, GLOBAL_ALLOC));
        normalMap = {};

        // A floor beside a wall can have an empty footprint on one side of a
        // cell face. Only the shared X layer is dim. Both far layers are bright.
        v = {};
        v.grid = {{-.9f, -.5f, 0}, {1.1f, .5f, 1}, {3, 2, 2}};
        v.cells.resize(2, ~0u);
        v.validity = {0xfffu};
        v.probes.resize(12);
        for (uint32_t i = 0; i < 12; ++i)
            std::fill_n(v.probes[i].rgb, 3, packHalf1x16(i % 3 == 1 ? 1.f : 8.f));
        v.cellVisibility.resize(2);
        v.cellVisibility[1].fill(255);
        check(float3(.28209479f));
        v.cellVisibility[1].fill(0xaa); // Neighbor sees only its far face.
        check(float3(0));
        v.cellVisibility[1].fill(255);
        v.cellVisibility[0].fill(0x55); // The shared face includes probes behind the receiver.
        check(float3(8 * .28209479f));
        v.cellVisibility[1] = {0, 0, 0, 0, 0x50, 0, 0x50, 0};
        check(float3(.28209479f)); // The mirrored octant sees only the shared +Z probes.
        v.grid.lower.x = -.8f;
        v.grid.upper.x = 1.2f;
        check(float3(8 * .28209479f)); // Insufficient weight advantage.
        v.grid.lower.x = -1.1f;
        v.grid.upper.x = .9f;
        v.cellVisibility[0].fill(255);
        v.cellVisibility[1].fill(0);
        check(float3(.28209479f)); // Same shared probes going the other way.
        v.cellVisibility[0].fill(0xa0);
        v.cellVisibility[1].fill(0xaa);
        check(float3(.28209479f));
        v.grid.lower.x = -1.5f;
        v.grid.upper.x = .5f;
        v.cellVisibility[1].fill(0);
        check(float3(0)); // Too far from the face.

        // Classroom wall below a ceiling. The lower neighbor's 0xf0 maps to 0x30 here.
        v.grid = {{-.5f, -1.1f, -.08f}, {.5f, .9f, .92f}, {2, 3, 2}};
        for (uint32_t i = 0; i < 12; ++i)
            std::fill_n(v.probes[i].rgb, 3, packHalf1x16(i == 8 || i == 9 ? 1.f : 8.f));
        v.cellVisibility[0] = {0xa0, 0xf0, 0x20, 0x30, 0xf0, 0xf0, 0xf0, 0xf0};
        v.cellVisibility[1].fill(0xcc);
        check(float3(.28209479f));
        v.cellVisibility[1][0] = 0; // Empty-octant cells retain the empty-footprint fallback only.
        check(float3(8 * .28209479f));
        v.cellVisibility[1].fill(0x0c); // Only the far edge survives at a finer level.
        check(float3(.28209479f));
        v.cellVisibility[1][0] = 0xcc; // A partial face needs agreement from every octant.
        check(float3(8 * .28209479f));
        v.cellVisibility[1].fill(0x03); // Local visibility already reaches the near face.
        check(float3(8 * .28209479f));

        // The same wall in a grid with local +Y pointing out of the receiver.
        v.grid = {{-.5f, -.08f, -1.1f}, {.5f, .92f, .9f}, {2, 2, 3},
                  mat3(float3(1, 0, 0), float3(0, 0, 1), float3(0, -1, 0))};
        for (uint32_t i = 0; i < 12; ++i)
            std::fill_n(v.probes[i].rgb, 3, packHalf1x16(i == 6 || i == 7 ? 1.f : 8.f));
        v.cellVisibility[0].fill(0xcc);
        v.cellVisibility[1].fill(0xf0);
        check(float3(.28209479f));
        v.cellVisibility[1].fill(0);
        check(float3(.28209479f));

        // A blind -Y face at an inside corner. Only the +X/-Y diagonal sees the shared front probe.
        v.grid = {{-.9f, -1.1f, -.08f}, {1.1f, .9f, .92f}, {3, 3, 2}};
        v.probes.resize(18);
        v.validity = {(1u << 18) - 1};
        v.cells.resize(4, ~0u);
        v.cellVisibility.assign(4, FProbeCellVisibility{});
        for (uint32_t i = 0; i < 18; ++i)
            std::fill_n(v.probes[i].rgb, 3, packHalf1x16(i == 13 ? 1.f : 8.f));
        v.cellVisibility[2].fill(0xcc);
        v.cellVisibility[1][6] = 0x40;
        check(float3(.28209479f));
        v.cellVisibility[1][6] = 0x44; // A rear probe on the edge vetoes the replacement.
        check(float3(8 * .28209479f));
        v.cellVisibility[1][6] = 0x40;
        v.cellVisibility[0][7] = 0x33; // Seeing only non-shared probes is not a blind center.
        check(float3(8 * .28209479f));

        // Crossing +Z puts the entire new shared face in front, even on thin trim.
        v.grid = {{-.5f, -1.1f, -.34f}, {.5f, .9f, 1.66f}, {2, 3, 3}};
        for (uint32_t i = 0; i < 18; ++i)
            std::fill_n(v.probes[i].rgb, 3, packHalf1x16(i == 8 || i == 9 ? 1.f : 8.f));
        v.cellVisibility[3].fill(0xcc);
        v.cellVisibility[2].fill(255);
        v.cellVisibility[0].fill(255);
        check(float3(8 * .28209479f));
        v.cellVisibility[0].fill(0);
        check(float3(.28209479f));

        // Cross from child 4 into child 13. If it is missing, use the parent.
        v = {};
        v.grid = {{-1.5f, -1.5f, -2.34f}, {1.5f, 1.5f, 6.66f}, {2, 2, 2}};
        v.bakeOptions = FProbeVolume::AdaptiveLayout | FProbeVolume::SecondLevel;
        v.cells = {0};
        v.children.resize(27, ~0u);
        v.children[4] = 1;
        v.children[13] = 2;
        v.validity = {0x3ffu};
        v.probes.resize(10);
        v.bricks.resize(3);
        std::fill_n(v.bricks[0].index, 64, 8u);
        std::fill_n(v.bricks[2].index, 64, 9u);
        std::fill_n(v.probes[8].rgb, 3, packHalf1x16(1.f));
        std::fill_n(v.probes[9].rgb, 3, packHalf1x16(4.f));
        v.cellVisibility.resize(1 + 3 * 27);
        v.cellVisibility[1 + 13].fill(255);
        v.cellVisibility[1 + 2 * 27 + 4].fill(255);
        check(float3(4 * .28209479f));
        CHECK(!(v.brickNeighbors[1] & (1u << 22))); // +Z is refined.
        v.children[13] = ~0u;
        v.bricks.resize(2);
        v.cellVisibility.resize(1 + 2 * 27);
        check(float3(.28209479f));
        CHECK(v.brickNeighbors[1] & (1u << 22));

        // A shared +X face across two different L2 parents.
        v = {};
        v.grid = {{-2.97f, -1.5f, -1}, {3.03f, 1.5f, 2}, {3, 2, 2}};
        v.bakeOptions = FProbeVolume::AdaptiveLayout | FProbeVolume::SecondLevel;
        v.cells = {0, 1};
        v.children.resize(54, ~0u);
        v.children[14] = 2;
        v.children[27 + 12] = 3;
        v.probes.resize(12);
        v.validity = {0xfffu};
        std::fill_n(v.probes[0].rgb, 3, packHalf1x16(8.f));
        std::fill_n(v.probes[1].rgb, 3, packHalf1x16(1.f));
        v.bricks.resize(4);
        for (uint32_t i = 0; i < 16; ++i)
            v.bricks[2].index[4 * i + 3] = v.bricks[3].index[4 * i] = 1;
        v.cellVisibility.resize(2 + 4 * 27);
        v.cellVisibility[2 + 14].fill(255);
        v.cellVisibility[2 + 2 * 27 + 14].fill(0x55);
        v.cellVisibility[2 + 3 * 27 + 12].fill(0x50);
        check(float3(.28209479f));
        v.children[27 + 12] = ~0u;
        v.bricks.resize(3);
        v.cellVisibility.resize(2 + 3 * 27);
        check(float3(8 * .28209479f));
    }

    // Each of 16 x 16 non-overlapping cells carries one mask. First check the
    // centroid with XYZ colors, then isolate the individual corner weights.
    static void CheckProbeMasks(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box)
    {
        FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1)};
        camera.RefreshMatrices();
        const mat4 inv = inverse(camera.proj * camera.view);
        auto point = [&](int x, int y)
        {
            auto q = inv * float4((x + .5f) / 32 - 1, 1 - (y + .5f) / 32, camera.zNear / 1.5f, 1);
            return float3(q) / q.w;
        };
        float spacing = length(point(17,16) - point(16,16));
        const float3 f(.31f,.49f,.68f);
        float3 lower = min(point(16,16), point(46,46)) + spacing * (float3(0,0,.065f) - f);
        FProbeVolume v;
        v.grid = {lower, lower + float3(31,31,1) * spacing, {32,32,2}};
        CHECK(v.SetFullCoverage());
        v.probes.resize(v.grid.Size());
        v.validity.resize(v.grid.Size() / 32);
        v.samplePositions.resize(v.probes.size());
        v.cells.resize(31 * 31, ~0u);
        Vector<ExpectedPixel> expected(GLOBAL_ALLOC);
        auto expect = [&](int x, int y, float3 dc)
        {
            for (int j = 0; j < 3; ++j)
            {
                float light = .28209479f * dc[j];
                int code = int(std::round(255.f * std::pow(light / (1 + light), 1.f / 2.2f)));
                expected.push_back({x, y, code, j});
            }
        };
        for (uint32_t mask = 0; mask < 256; ++mask)
        {
            int x = 16 + 2 * int(mask % 16), y = 16 + 2 * int(mask / 16);
            uint3 cell = uint3((point(x,y) - lower) / spacing);
            float3 sum(0);
            float total = 0;
            for (uint32_t k = 0; k < 8; ++k)
            {
                uint3 c(k & 1, (k >> 1) & 1, k >> 2);
                uint3 p = cell + c;
                uint32_t i = p.x + 32 * (p.y + 32 * p.z);
                for (int j = 0; j < 3; ++j)
                    v.probes[i].rgb[j] = packHalf1x16(.5f + float(c[j]) * 3);
                if (!(mask & (1u << k))) continue;
                v.validity[i / 32] |= 1u << (i % 32);
                float3 w = mix(1.f - f, f, float3(c));
                float weight = w.x * w.y * w.z;
                sum += float3(c) * weight;
                total += weight;
            }
            expect(x, y, total ? .5f + 3.f * sum / total : float3(0));
        }
        auto check = [&]
        {
            ProbeVolumeHandle h;
            CHECK(v.FinalizeSampling());
            CHECK(gpu.Upload(v, h) == GPUScene::Result::Ready);
            auto t = gpu.BeginScene(1, 1, 1);
            t.probeField = h;
            t.instances[0] = {.resourceIndex = box.index};
            t.materials[0] = {.baseColorFactor = float4(1)};
            t.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
            gpu.EndScene(t);
            CheckProbePixels(ctx, gpu, {}, 4, expected);
            gpu.Retire(h);
        };
        check();
        // Reproduce the same 256 masks with valid probes and visibility confined to f's octant.
        std::ranges::fill(v.validity, ~0u);
        v.cellVisibility.resize(v.cells.size());
        for (uint32_t mask = 0; mask < 256; ++mask)
        {
            int x = 16 + 2 * int(mask % 16), y = 16 + 2 * int(mask / 16);
            uint3 cell = uint3((point(x,y) - lower) / spacing);
            v.cellVisibility[cell.x + 31 * cell.y][4] = uint8_t(mask);
        }
        check();

        // Move the grid under the same pixels, preserving the corner colors.
        auto filtered = [&](float3 fraction, FProbeCellVisibility masks, float3 dc)
        {
            v.grid.lower = lower + spacing * (f - fraction);
            v.grid.upper = v.grid.lower + float3(31,31,1) * spacing;
            std::ranges::fill(v.cellVisibility, masks);
            expected.clear();
            expect(32, 32, dc);
            check();
        };
        // Classroom blind: at the Y midpoint, corners 4, 6 and 7 have visibility
        // 1, 1 and .5. Normalize once after blending, not once per octant.
        const FProbeCellVisibility blind{0,0,0,0,0x50,0x50,0xd0,0xd0};
        filtered({.5f,.5f,.8f}, blind, .5f + 3.f * float3(.2f,.6f,1));

        // Only corner 4 is in the octants. Restore 5 and 7 on a +Z receiver
        // near the +X face. A parallel surface at a different height must
        // still see 4, as must a point too far from the shared face.
        const float4 hit(0, 0, .115f, float(0x4000 | (2 << 8) | 0xa0));
        const float4 wall(1, 0, .4f, hit.w);
        const float4 hits[]{wall, wall, hit, hit};
        Vector<ProbeVisibility::SurfaceMasks> surfaces(v.cells.size(), ProbeVisibility::ResolveSurfaces(hits), GLOBAL_ALLOC);
        Vector<ProbeVisibility::FaceMasks> flips(v.cells.size(), ProbeVisibility::FaceMasks{}, GLOBAL_ALLOC);
        CHECK(ProbeVisibility::PackFaces(v, flips, surfaces));
        const FProbeCellVisibility missed{0,0,0,0,0x10,0x10,0x10,0x10};
        filtered({.91f,.5f,.68f}, missed, .5f + 3.f * float3(1,.5f,1));
        filtered({.91f,.5f,.64f}, missed, .5f + 3.f * float3(0,0,1));
        filtered({.85f,.5f,.68f}, missed, .5f + 3.f * float3(0,0,1));
        filtered({.60f,.5f,.68f}, missed, .5f + 3.f * float3(0,0,1));
        v.sharedFaces.clear();

        // Each octant sees only its corresponding corner. All eight centers
        // are in front of the surface at Z=.2475, just inside the lower center.
        const float3 p(.375f,.625f,.3125f);
        const float3 t = smoothstep(float3(.25f), float3(.75f), p);
        filtered(p, {1,2,4,8,16,32,64,128}, .5f + 3.f * p * t / (p * t + (1.f - p) * (1.f - t)));

        // A single centroid also passes the XYZ checks above. Light three
        // separate corners per draw and compare with an eight-corner sum.
        v.grid.lower = lower;
        v.grid.upper = lower + float3(31,31,1) * spacing;
        auto checkWeights = [&](int first, bool mixed)
        {
            expected.clear();
            float blend = smoothstep(.25f, .75f, f.y);
            for (int mask = 0; mask < 256; ++mask)
            {
                int x = 16 + 2 * (mask % 16), y = 16 + 2 * (mask / 16);
                uint3 cell = uint3((point(x,y) - lower) / spacing);
                // Only the upper Z centers survive. This permutation across Y
                // exercises all 15 nonempty partitions in the mixed path.
                uint8_t a = uint8_t(mask), b = mixed ? uint8_t(3 * mask + 18) : a;
                v.cellVisibility[cell.x + 31 * cell.y] = {0,0,0,0,a,a,b,b};
                float3 sum(0);
                float total = 0;
                for (int k = 0; k < 8; ++k)
                {
                    uint3 c(k & 1, (k >> 1) & 1, k >> 2);
                    uint3 q = cell + c;
                    auto& sh = v.probes[q.x + 32 * (q.y + 32 * q.z)];
                    float3 w = mix(1.f - f, f, float3(c));
                    float weight = w.x * w.y * w.z * mix(float((a >> k) & 1), float((b >> k) & 1), blend);
                    for (int j = 0; j < 3; ++j)
                    {
                        float dc = k == first + j ? 3.f : 0.f;
                        sh.rgb[j] = packHalf1x16(dc);
                        sum[j] += dc * weight;
                    }
                    total += weight;
                }
                expect(x, y, total ? sum / total : float3(0));
            }
            check();
        };
        for (int first : {0, 3, 5})
        {
            checkWeights(first, false);
            checkWeights(first, true);
        }
        // RGB now isolates corners 5, 6 and 7. One centroid gave 8%, 48%, 12%.
        filtered({.5f,.5f,.8f}, blind, 3.f * float3(0,.4f,.2f));
    }

    static void CheckSharedFaces()
    {
        for (uint32_t axis = 0; axis < 3; ++axis)
        {
            FProbeVolume v;
            v.grid.counts = uint3(2);
            ++v.grid.counts[axis];
            v.grid.upper = float3(v.grid.counts - 1u);
            CHECK(v.SetFullCoverage());
            v.probes.resize(v.grid.Size());
            v.samplePositions.resize(v.grid.Size());
            v.validity = {0xfffu};
            v.cells.assign(2, ~0u);
            v.cellVisibility.resize(2);
            v.cellVisibility[0][7] = 128;
            CHECK(v.FinalizeSampling());
            auto tasks = ProbeVisibility::FindDisputes(v);
            float3 center(.75f);
            center[axis] = 1;
            CHECK(tasks.size() == 1 && tasks[0].disputed == 8 && tasks[0].center == center);
            uint32_t tap = 7 ^ (1u << axis);
            Vector<ProbeVisibility::FaceMasks> masks(2, ProbeVisibility::FaceMasks{}, GLOBAL_ALLOC);
            ProbeVisibility::ResolveFace(v, tasks[0], 16, masks);
            CHECK(ProbeVisibility::PackFaces(v, masks));
            CHECK(v.sharedFaces.empty());
            ProbeVisibility::ResolveFace(v, tasks[0], 8, masks);
            CHECK(masks[1][axis * 2] == 1ull << (9 * tap));
            ProbeVisibility::ResolveFace(v, tasks[0], 0, masks);
            CHECK(masks[0][axis * 2 + 1] == 1ull << 63);
            CHECK(ProbeVisibility::PackFaces(v, masks));
            Vector<unsigned char> bytes(GLOBAL_ALLOC);
            FProbeVolume decoded;
            CHECK(EncodeProbeVolume(v, bytes) && DecodeProbeVolume(bytes, decoded));
            CHECK(decoded.sharedFaces == v.sharedFaces && decoded.sharedFaces.size() == 6);
            decoded.sharedFaces[0] += 64;
            CHECK(!decoded.Valid());
            decoded.sharedFaces = v.sharedFaces;
            decoded.sharedFaces[2] |= 1;
            CHECK(!decoded.Valid());
            CHECK(!DecodeProbeVolume({bytes.data(), bytes.size() - 4}, decoded));

            // Both sides miss valid corners even with no XOR disagreement.
            auto queries = ProbeVisibility::FindSurfaces(v);
            CHECK(queries.size() == 2 && queries[0].sides == (2u << (2 * axis)) &&
                  queries[1].sides == (1u << (2 * axis)) && queries[0].missed == 0x7f);
            auto side = 2 * axis + 1;
            uint32_t corner = 1u << (1u << axis);
            float3 normal(0);
            normal[axis] = 1;
            float4 first(PackUnitOctahedralSnorm(normal), .4f, float(0x4000u | (256u << side) | corner));
            float4 second(PackUnitOctahedralSnorm(normalize(normal - 1.f)), .1f, first.w);
            float4 samples[]{first, first, second, second};
            ProbeVisibility::SurfaceMasks surfaces[2]{ProbeVisibility::ResolveSurfaces(samples), {}};
            CHECK(surfaces[0].entry == ((side << 8) | corner));
            CHECK(ProbeVisibility::PackFaces(v, masks, surfaces));
            CHECK(EncodeProbeVolume(v, bytes) && DecodeProbeVolume(bytes, decoded));
            CHECK(decoded.sharedFaces == v.sharedFaces && decoded.sharedFaces.size() == 9);
            decoded.sharedFaces[2] |= 1u << 6; // corner 0 is outside the positive face
            CHECK(!decoded.Valid());
            decoded.sharedFaces = v.sharedFaces;
            decoded.sharedFaces[2] |= 7u << 14; // invalid side
            CHECK(!decoded.Valid());
            decoded.sharedFaces = v.sharedFaces;
            decoded.sharedFaces[2] &= 63u; // no plane follows this escape
            CHECK(!decoded.Valid());
            samples[1].w += 1; // conflicting first plane vetoes a partial face
            CHECK(!ProbeVisibility::ResolveSurfaces(samples).entry);
            samples[1] = first;
            samples[3] = {}; // no confirmation for the second plane
            CHECK(!ProbeVisibility::ResolveSurfaces(samples).entry);
            v.validity[0] = 0;
            CHECK(ProbeVisibility::FindDisputes(v).empty());
            CHECK(ProbeVisibility::FindSurfaces(v).empty());
            v.validity[0] = 0xfffu;
            v.cellVisibility[1][tap] = uint8_t(1u << tap);
            CHECK(ProbeVisibility::FindDisputes(v).empty());
        }
        // X = 1 crosses two L1 bricks and their L2 children. Coincident sites
        // with different physical probe IDs must not share a result.
        FProbeVolume split;
        split.grid = {{0, 0, 0}, {2, 1, 1}, {3, 2, 2}};
        CHECK(split.SetFullCoverage());
        split.cells = {0, 1};
        split.children.assign(54, ~0u);
        split.children[2] = 2;
        split.children[27] = 3;
        split.bricks.resize(4);
        split.cellVisibility.resize(2 + 4 * 27);
        for (uint32_t b : {0u, 2u})
        {
            split.bricks[b].index[3] = 12 + b;
            split.cellVisibility[2 + 27 * b + 2][1] = 2;
        }
        CHECK(ProbeVisibility::FindDisputes(split).empty());
        split.bricks[1].index[0] = 12;
        split.bricks[3].index[0] = 14;
        auto tasks = ProbeVisibility::FindDisputes(split);
        CHECK(tasks.size() == 2 && tasks[0].right == 2 + 27 && tasks[1].right == 2 + 3 * 27);
        std::fprintf(stderr, "Shared face mapping and codec checks passed\n");
    }

    static void CheckCellVisibility(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box)
    {
        auto scene = gpu.BeginScene(1, 1, 1, false);
        scene.instances[0] = {.scale = {.0002f, 4, 4}, .resourceIndex = box.index};
        scene.materials[0] = {.baseColorFactor = float4(1)};
        scene.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
        gpu.EndScene(scene);
        uint32_t wall = 1;
        ProbeBakeSettings settings{.grid = {{-1,-1,-1},{1,1,1},{2,2,2}}, .samples = 64,
                                   .contributors = {&wall, 1}, .adaptive = true,
                                   .precomputeRadianceTransfer = false, .surfaceCache = false};
        ProbePlacement baseOnly{settings.grid, 0, 0};
        settings.regions = {&baseOnly, 1};
        FProbeVolume v;
        String error;
        FProbeDebug debug;
        auto bake = [&]
        {
            CHECK_MSG(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, settings, v, error, &debug),
                      "{}", error);
            CHECK((v.validity[0] & 255u) == 255 && debug.uncoveredCells == 0);
        };
        bake();
        CHECK(debug.leafCells == 1 && debug.disagreeingCells == 1);
        const FProbeCellVisibility split{0x55, 0xaa, 0x55, 0xaa, 0x55, 0xaa, 0x55, 0xaa};
        CHECK(v.cellVisibility.size() == 1 && v.cellVisibility[0] == split);
        // The positive-X centers are only 0.2 mm outside the wall. A surface-ray bias would skip it.
        settings.grid.lower.x = -.7497f;
        settings.grid.upper.x = .2503f;
        bake();
        CHECK(v.cellVisibility[0] == split);
        settings.grid.lower.x = -1;
        settings.grid.upper.x = 1;
        wall = 0;
        bake();
        CHECK(debug.leafCells == 1 && debug.disagreeingCells == 0);
        CHECK(std::ranges::all_of(v.cellVisibility[0], [](uint8_t mask) { return mask == 255; }));
        wall = 1;
        settings.regions = {};
        bake();
        CHECK(v.bricks.size() == 1 && debug.leafCells == 27 && debug.disagreeingCells == 9);
        CHECK(v.cellVisibility.size() == 28 && v.cellVisibility[0] == split);
        for (uint32_t i = 0; i < 27; ++i)
            CHECK((v.cellVisibility[i + 1] == split) == (i % 3 == 1));

        Vector<unsigned char> bytes(GLOBAL_ALLOC);
        FProbeVolume decoded;
        CHECK(EncodeProbeVolume(v, bytes) && DecodeProbeVolume(bytes, decoded));
        CHECK(decoded.cellVisibility == v.cellVisibility);
        CHECK(decoded.samplePositions.size() == v.probes.size() && decoded.samplePositions == v.samplePositions);
        decoded.bakeOptions |= 1u << 8;
        CHECK(!decoded.Valid());
        decoded.bakeOptions = v.bakeOptions;
        CHECK(!DecodeProbeVolume({bytes.data(), bytes.size() - 1}, decoded));
        decoded.samplePositions[0].x = std::numeric_limits<float>::infinity();
        CHECK(!decoded.Valid());
        decoded.samplePositions.clear();
        CHECK(!decoded.Valid());
        decoded.samplePositions = v.samplePositions;
        CHECK(decoded.brickNeighbors == v.brickNeighbors && decoded.brickNeighbors.size() == 1);
        decoded.brickNeighbors[0] = 1u << 13;
        CHECK(!decoded.Valid());
        decoded.brickNeighbors[0] = 0;
        decoded.cellVisibility.resize(27);
        CHECK(!decoded.Valid());

        // At x=0 the thin wall is beyond both octant centers in cell 0.
        // The front surface can still see all four corners on the shared face.
        settings.grid = {{-.82f,-.5f,-.5f},{1.18f,.5f,.5f},{3,2,2}};
        baseOnly.box = settings.grid;
        settings.regions = {&baseOnly, 1};
        bake();
        CHECK(std::ranges::all_of(v.cellVisibility[0], [](uint8_t mask) { return mask == 0x55; }));
        CHECK(debug.surfaceCells == 1 && !debug.surfacePlanes);

        // Terminate the wall at a perpendicular cap. Both surfaces see just
        // the two low-Y, high-X probes, despite neither being in the octants.
        auto corner = gpu.BeginScene(2, 1, 1, false);
        corner.instances[0] = {.transform = {0,-.7f,0}, .scale = {.0002f,2,4}, .resourceIndex = box.index};
        corner.instances[1] = {.transform = {0,.3f,0}, .scale = {4,.0002f,4}, .resourceIndex = box.index};
        corner.materials[0] = {.baseColorFactor = float4(1)};
        corner.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
        gpu.EndScene(corner);
        settings.contributors = {};
        bake();
        CHECK(debug.surfacePlanes >= 2 && !v.sharedFaces.empty());
        CHECK(v.sharedFaces[0] == (2u << 6) && ((v.sharedFaces[2] >> 6) & 0x7ff) == 0x122);

        // Two children touch across a parent boundary. Other neighbors along
        // the shared face are coarse. Test the two opposite stencil bits.
        FProbeVolume pair;
        pair.grid = {{0, 0, 0}, {2, 1, 1}, {3, 2, 2}};
        CHECK(pair.SetFullCoverage());
        pair.probes.resize(pair.grid.Size());
        pair.validity = {0xffeu};
        pair.samplePositions.resize(pair.probes.size());
        pair.cells = {0, 1};
        pair.bakeOptions = FProbeVolume::AdaptiveLayout | FProbeVolume::SecondLevel;
        pair.children.resize(54, ~0u);
        pair.children[14] = 2;
        pair.children[27 + 12] = 3;
        pair.bricks.resize(4);
        CHECK(pair.FinalizeSampling());
        CHECK(!(pair.brickNeighbors[2] & (1u << 14)) && !(pair.brickNeighbors[3] & (1u << 12)));
        CHECK(pair.brickNeighbors[2] & (1u << 17));
        CHECK(pair.cellValidity[0] == 0xfffeu); // Only the first base corner is invalid. Bricks reference probe 0.
        CHECK(EncodeProbeVolume(pair, bytes) && DecodeProbeVolume(bytes, decoded));
        CHECK(decoded.brickNeighbors == pair.brickNeighbors && decoded.cellValidity == pair.cellValidity);
        pair.children[27 + 12] = 2;
        CHECK(!pair.Valid());
    }

    static void PollBake(ProbeBake& bake, GPUScene& gpu, String& error, bool untilSubmitted = false)
    {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (!bake.Complete())
        {
            float progress = bake.Progress();
            CHECK_MSG(bake.Advance(gpu, error), "{}", error);
            CHECK(bake.Progress() >= progress && bake.Progress() <= 1 && bake.InFlight() <= 2);
            if (untilSubmitted && bake.InFlight())
                return;
            CHECK(std::chrono::steady_clock::now() < deadline);
            std::this_thread::yield();
        }
        CHECK(!bake.InFlight() && bake.Progress() == 1);
    }

    static void CheckLocalReflections(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box)
    {
        auto source = gpu.BeginScene(1, 1, 1, false);
        source.instances[0] = {.resourceIndex = box.index};
        source.materials[0] = {.baseColorFactor = {0, 0, 0, 1}, .emissiveFactor = {4, 0, 0}};
        source.lights[0] = {.flags = kGSLightTypeEnvironment, .color = {0, 1, 0}, .power = 1};
        gpu.EndScene(source);

        ProbeBake bake;
        FTexture capture(GLOBAL_ALLOC);
        Array<float, 9> sh{};
        String error;
        // The second batch has just one active lane. The cube occupies -Z and the +Z hemisphere sees green sky.
        CHECK_MSG(
            bake.BeginReflection(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, {0, 0, 1}, 32, 65, {}, error),
            "{}", error);
        while (!bake.Complete())
            CHECK_MSG(bake.Advance(gpu, error), "{}", error);
        CHECK_MSG(bake.FinishReflection(capture, sh, ctx.jobs.get(), error), "{}", error);
        CHECK(capture.GetViewDimension() == RHITextureDimension::ECube && capture.GetNumLayers() == 6);
        CHECK(capture.GetWidth() == 32 && capture.GetHeight() == 32 && capture.GetNumMips() == 6);
        CHECK(capture.GetFormat() == RHIResourceFormat::E5B9G9R9Ufloat && capture.GetBpp() == 32);
        auto faceCenter = [&](uint32_t face)
        {
            auto words = reinterpret_cast<uint32_t const*>(capture.GetSubresource(0, face).data());
            return unpackF3x9_E1x5(words[16 * 32 + 16]);
        };
        auto red = faceCenter(5);   // -Z looks from (0, 0, 1) straight at the red cube at the origin.
        auto green = faceCenter(4); // +Z looks away into the green sky.
        CHECK(red.x > 3.9f && red.y < .01f);
        CHECK(green.x < .01f && green.y > .99f);
        CHECK(sh[0] > 2 && std::ranges::all_of(sh, [](float x) { return std::isfinite(x); }));

        // Cross-seam GGX prefilter and HDRI panorama reprojection round-trip.
        {
            FTexture seamCube(GLOBAL_ALLOC);
            seamCube.Initialize(RHIResourceFormat::R32G32B32A32SignedFloat, RHITextureDimension::ECube, 16, 16, 1, 1, 6);
            seamCube.bytes.resize(seamCube.GetSize(), 0);
            // Place a bright strip on +X right next to its -Z/+Z edges; +Z face starts completely dark.
            auto* posX = reinterpret_cast<float4*>(seamCube.GetSubresource(0, 0).data());
            for (uint32_t y = 0; y < 16; ++y)
                posX[y * 16 + 0] = float4(16.f, 8.f, 4.f, 1.f); // u near 0 on +X borders +Z (u near 1 on +Z).
            FTexture filtered = PrefilterEnvmapSpecular(seamCube, ctx.jobs.get(), GLOBAL_ALLOC);
            CHECK(filtered.GetViewDimension() == RHITextureDimension::ECube && filtered.GetNumMips() == 5);
            // Adjacent +Z border texel at mip 2 must receive filtered energy across the cube edge seam.
            auto* posZMip2 = reinterpret_cast<uint32_t const*>(filtered.GetSubresource(2, 4).data());
            float3 bled = unpackF3x9_E1x5(posZMip2[2 * 4 + 3]);
            CHECK(bled.x > .1f && bled.x > bled.y && bled.y > bled.z);

            FTexture reprojected = ReprojectCubemapToPanorama(capture, 128, ctx.jobs.get(), GLOBAL_ALLOC);
            CHECK(reprojected.GetWidth() == 128 && reprojected.GetHeight() == 64);
            float2 uvNegZ = EquirectDirectionToUV({0, 0, -1});
            float2 uvPosZ = EquirectDirectionToUV({0, 0, 1});
            auto const* pano = reinterpret_cast<float4 const*>(reprojected.bytes.data());
            float4 pRed = SampleF32Bilinear({pano, 128 * 64}, 128, 64, uvNegZ.x, uvNegZ.y);
            float4 pGreen = SampleF32Bilinear({pano, 128 * 64}, 128, 64, uvPosZ.x, uvPosZ.y);
            CHECK(pRed.x > 3.8f && pRed.y < .05f && pGreen.x < .05f && pGreen.y > .95f);
        }

        // Dynamic CPU, UAV, and RTV cubemap allocation & GPU execution.
        {
            TextureHandle dynCpuCube, dynUavCube, dynRtvCube;
            CHECK(gpu.Allocate(RHITextureDesc{.dimension = RHITextureDimension::ECube,
                                              .extent = {4, 4, 1},
                                              .format = RHIResourceFormat::E5B9G9R9Ufloat,
                                              .mipLevels = 1,
                                              .arrayLayers = 6},
                               dynCpuCube, false, "Dynamic CPU cube") == GPUScene::Result::Ready);
            CHECK(gpu.Allocate(RHITextureDesc{.dimension = RHITextureDimension::ECube,
                                              .usage = RHITextureUsageBits::StorageImage,
                                              .extent = {4, 4, 1},
                                              .format = RHIResourceFormat::R16G16B16A16SignedFloat,
                                              .mipLevels = 1,
                                              .arrayLayers = 6},
                               dynUavCube, true, "Dynamic UAV cube") == GPUScene::Result::Ready);
            CHECK(gpu.Allocate(RHITextureDesc{.dimension = RHITextureDimension::ECube,
                                              .usage = RHITextureUsageBits::RenderTarget,
                                              .extent = {4, 4, 1},
                                              .format = RHIResourceFormat::R8G8B8A8Unorm,
                                              .mipLevels = 1,
                                              .arrayLayers = 6},
                               dynRtvCube, true, "Dynamic RTV cube") == GPUScene::Result::Ready);
            CHECK(dynCpuCube.pool == TexturePoolKind::ECube && dynUavCube.pool == TexturePoolKind::ECube &&
                  dynRtvCube.pool == TexturePoolKind::ECube);
            FTexture dynSrc(GLOBAL_ALLOC);
            dynSrc.Initialize(RHIResourceFormat::E5B9G9R9Ufloat, RHITextureDimension::ECube, 4, 4, 1, 1, 6);
            dynSrc.bytes.resize(dynSrc.GetSize(), 0);
            gpu.BeginDynamicUpdate();
            gpu.UpdateDynamicTextureCPU(dynCpuCube, dynSrc);
            (void)gpu.UpdateDynamicTextureGPU(dynUavCube, GPUScene::DynamicTextureGPUAccess::UAV);
            (void)gpu.UpdateDynamicTextureGPU(dynRtvCube, GPUScene::DynamicTextureGPUAccess::RTV);
            gpu.EndDynamicUpdate();

            auto* r = ctx.renderer.get();
            r->BeginSetup();
            auto dynResources = CreateGPUSceneRendererResources(r, &gpu);
            BuildGPUSceneUpdatePass(r, dynResources);
            auto uavDone = r->CreatePass(
                "Dynamic Cube UAV Transition", RHIDeviceQueueType::Graphics, 0u,
                [&](PassHandle self, Renderer* ren) { ren->MakePassUncullable(self); },
                [&](PassHandle, Renderer*, RHICommandList* cmd)
                {
                    gpu.BeginDynamicTextureGPU(cmd, TexturePoolKind::ECube, GPUScene::DynamicTextureGPUAccess::UAV);
                    gpu.EndDynamicTextureGPU(cmd, TexturePoolKind::ECube, GPUScene::DynamicTextureGPUAccess::UAV);
                });
            (void)uavDone;
            BuildGPUSceneRenderToTexturePass(
                r, "Dynamic Cube RTV", dynResources, dynRtvCube,
                [](PassHandle self, Renderer* ren) { ren->MakePassUncullable(self); },
                [](PassHandle, Renderer*, RHICommandList*) {});
            r->EndSetup();
            Examples_NewFrame(r);
            r->WaitForFrame();
            Examples_ResetRenderer(ctx);
        }

        // Six chunks, each with a single trailing sample in the second submission.
        {
            ProbeBake async(ProbeBake::Execution::Async);
            FTexture expected(GLOBAL_ALLOC), result(GLOBAL_ALLOC);
            Array<float, 9> a{}, b{};
            CHECK(bake.BeginReflection(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, {0, 0, 1}, 64, 513,
                                       {}, error));
            PollBake(bake, gpu, error);
            CHECK(bake.FinishReflection(expected, a, ctx.jobs.get(), error));
            CHECK(async.BeginReflection(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, {0, 0, 1}, 64, 513,
                                       {}, error));
            PollBake(async, gpu, error, true);
            CHECK(async.InFlight() == 2 && async.Progress() == 0);
            PollBake(async, gpu, error);
            CHECK(async.TracedPaths() == 6 * 64 * 64 * 513);
            CHECK(async.FinishReflection(result, b, ctx.jobs.get(), error));
            CHECK(expected.bytes == result.bytes && a == b);
        }

        TextureHandle texture;
        CHECK(gpu.Upload(capture, texture) == GPUScene::Result::Ready);
        GSReflectionProbe probe{};
        for (int axis = 0; axis < 3; ++axis)
            probe.worldToBox[axis][axis] = .5f;
        probe.captureOrigin = {0, 0, 1};
        probe.texture = texture.index;
        probe.mipCount = capture.GetNumMips();
        probe.maximumGain = 1;
        std::copy(sh.begin(), sh.end(), probe.referenceSH);

        FProbeVolume dark;
        dark.grid = {{-2, -2, -2}, {2, 2, 2}, {3, 3, 3}};
        CHECK(dark.SetFullCoverage());
        dark.probes.resize(dark.grid.Size());
        ProbeVolumeHandle field;
        CHECK(gpu.Upload(dark, field) == GPUScene::Result::Ready);
        float receiverX = 0;
        bool viewBack = false;
        auto render = [&](bool local, bool apv, bool screen = false, bool exact = false)
        {
            auto t = gpu.BeginScene(1, 1, 1);
            t.instances[0] = {.transform = {receiverX, 0, 0}, .resourceIndex = box.index};
            t.materials[0] = {.baseColorFactor = float4(1), .metallicFactor = 1, .roughnessFactor = .03f};
            t.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
            if (local)
                t.reflectionProbes = {&probe, 1};
            if (apv)
                t.probeField = field;
            gpu.EndScene(t);
            CHECK(gpu.HasNormalizedReflections() == (local && probe.maximumGain > 0));
            RendererConfig cfg{.viewFlags = {}, .renderExtent = {64, 64}};
            cfg.probeExactVisibility = exact;
            if (screen)
                cfg.viewFlags |= ViewFlagsBits::EnableRasterRTScreenReflections;
            RendererUBO ubo{};
            RendererOutputs out;
            auto* r = ctx.renderer.get();
            r->BeginSetup();
            auto resources = CreateGPUSceneRendererResources(r, &gpu);
            BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
            auto image = Examples_BuildTonemappingPass(r, &ubo, out, false);
            auto readback = Examples_ReadbackRGBA8(r, image, cfg.renderExtent);
            r->EndSetup();
            gpu.UpdateUBO(ubo);
            FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1)};
            camera.center.x = receiverX;
            if (viewBack)
                camera.rot = angleAxis(pi<float>(), float3(0, 1, 0)) * camera.rot;
            Examples_UpdateCameraUBO(ubo, r, camera, cfg);
            Examples_NewFrame(r);
            r->WaitForFrame();
            auto* pixels = r->DerefResource(readback).Get<RHIBuffer*>()->Map<unsigned char>();
            int value = pixels[4 * (32 * 64 + 32) + 1];
            Examples_ResetRenderer(ctx);
            return value;
        };
        int without = render(false, false), standalone = render(true, false);
        CHECK_MSG(without < 4 && standalone > 100, "Global sky {} and standalone reflection {}", without, standalone);
        int glossyMiss = render(true, false, true);
        CHECK_MSG(std::abs(glossyMiss - standalone) < 15, "Screen miss {} and base {}", glossyMiss, standalone);
        CHECK(render(true, true) < 4);
        CHECK(render(true, true, true) < 4);
        CHECK(render(true, true, false, true) < 4);
        receiverX = 1.75f; // The dark APV fades across the last metre of its lattice.
        int edge = render(true, true);
        CHECK_MSG(edge > 8 && edge < standalone, "APV edge {} and raw capture {}", edge, standalone);
        receiverX = 0;
        auto brightest = dark;
        for (auto& sample : brightest.probes)
            for (int k = 0; k < 3; ++k)
                sample.rgb[k] = packHalf1x16(20.f);
        gpu.Retire(field);
        CHECK(gpu.Upload(brightest, field) == GPUScene::Result::Ready);
        CHECK(std::abs(render(true, true) - standalone) <= 2);
        probe.maximumGain = 4;
        CHECK(render(true, true) > standalone + 8);
        gpu.Retire(field);
        CHECK(gpu.Upload(dark, field) == GPUScene::Result::Ready);
        probe.maximumGain = 0;
        CHECK(std::abs(render(true, true) - standalone) <= 2);
        probe.maximumGain = 1;
        std::fill_n(probe.referenceSH, 9, 0.f);
        CHECK(std::abs(render(true, true) - standalone) <= 2);
        // Both receivers reflect straight down -Z. The near box wall projects
        // the second receiver beyond the red cube's silhouette in the same capture.
        viewBack = true;
        probe.worldToBox[0].x = .25f;
        probe.worldToBox[2].z = 1.25f;
        CHECK(render(true, false) < 8);
        receiverX = 3.25f;
        CHECK(render(true, false) > 100);
        receiverX = 0;
        viewBack = false;
        probe.worldToBox[0].w = 2;
        CHECK(render(true, true) < 4);
        gpu.Retire(field);
        gpu.Retire(Vector<GeometryHandle>(GLOBAL_ALLOC), Vector<TextureHandle>({texture}, GLOBAL_ALLOC));
    }

    // The cube sees a constant field and no direct illumination. A screen miss
    // must preserve that field and deferred direct must not add it a second time.
    static void CheckProbeLighting(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box)
    {
        FProbeVolume field;
        field.grid = {{-2, -2, -2}, {2, 2, 2}, {2, 2, 2}};
        CHECK(field.SetFullCoverage());
        field.probes.resize(8);
        for (auto& probe : field.probes)
            for (int c = 0; c < 3; ++c)
                probe.rgb[c] = packHalf1x16(1.f / (1 << c));
        ProbeVolumeHandle handle;
        CHECK(gpu.Upload(field, handle) == GPUScene::Result::Ready);
        auto render = [&](uint32_t mask, uint32_t lights = 1u, bool bilinear = false,
                          RasterDenoiser mode = RasterDenoiser::Raw, uint32_t shadowScale = 50)
        {
            auto t = gpu.BeginScene(1, 1, lights);
            t.instances[0] = {.resourceIndex = box.index};
            t.materials[0] = {.baseColorFactor = float4(1), .metallicFactor = 0, .roughnessFactor = .6f};
            t.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
            for (uint32_t i = 1; i < lights; ++i)
                t.lights[i] = {.flags = kGSLightTypeDirectional, .color = float3(1),
                               .power = i == 1 ? 1.f : 0.f, .direction = {0, 0, -1}};
            t.probeField = handle;
            gpu.EndScene(t);

            auto* r = ctx.renderer.get();
            bool indirect = mask & 1, glossy = mask & 2, direct = mask & 4;
            RendererConfig cfg{.viewFlags = {}, .renderExtent = {64, 64}};
            if (indirect) cfg.viewFlags |= ViewFlagsBits::EnableRasterRTScreenIndirect;
            if (glossy) cfg.viewFlags |= ViewFlagsBits::EnableRasterRTScreenReflections;
            if (direct) cfg.viewFlags |= ViewFlagsBits::EnableRasterRTShadows;
            cfg.rasterDenoiser = mode;
            cfg.rasterBilinearUpsampling = bilinear;
            cfg.rasterShadowScalePercent = shadowScale;
            cfg.rasterGIScalePercent = direct ? 100 : 50;
            RendererUBO ubo{};
            RendererOutputs out;
            r->BeginSetup();
            auto resources = CreateGPUSceneRendererResources(r, &gpu);
            BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
            auto image = Examples_BuildTonemappingPass(r, &ubo, out, false);
            auto readback = Examples_ReadbackRGBA8(r, image, cfg.renderExtent);
            r->EndSetup();
            Vector<Renderer::DebugGraphNode> nodes(GLOBAL_ALLOC);
            Vector<Renderer::DebugGraphEdge> edges(GLOBAL_ALLOC);
            r->DbgGetGraph(nodes, edges);
            const bool directOnly = direct && !indirect && !glossy;
            bool fused = false, relax = false;
            bool lit = false, traced = false, packed = false, composed = false;
            for (auto const& node : nodes)
            {
                if (!node.used) continue;
                CHECK(node.name != "Probe lighting" && node.name != "Probe debug");
                lit |= node.name == "Lighting";
                traced |= node.name == "Raster RT direct lighting";
                packed |= node.name == "Pack raster direct lighting";
                composed |= node.name == "Raster screen lighting compose";
                fused |= node.name == "DIRECT upsample and compose";
                relax |= node.name == "NRD RELAX";
            }
            CHECK(lit && traced == direct);
            CHECK(fused == (directOnly && mode == RasterDenoiser::Auto));
            CHECK(relax == (FOUNDATION_WITH_NRD && mode != RasterDenoiser::Raw && !fused));
            CHECK(packed == (directOnly && !fused && (shadowScale != 100 || relax)));
            CHECK(composed == ((direct || indirect || glossy) && !fused));
            uint32_t count = 0;
            for (auto const& resource : r->GetTrackedResources())
                if (resource.name == "Screen probe GI")
                {
                    auto const& desc = resource.desc.Get<RHITextureDesc>();
                    CHECK(desc.arrayLayers == uint32_t(indirect) + uint32_t(glossy));
                    CHECK(desc.format == RHIResourceFormat::R32Uint);
                    ++count;
                }
            CHECK(count == uint32_t(indirect || glossy));
            gpu.UpdateUBO(ubo);
            FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1)};
            Examples_UpdateCameraUBO(ubo, r, camera, cfg);
            Examples_NewFrame(r);
            r->WaitForFrame();
            auto* pixel = r->DerefResource(readback).Get<RHIBuffer*>()->Map<unsigned char>() + 4 * (32 * 64 + 32);
            int3 value(pixel[0], pixel[1], pixel[2]);
            Examples_ResetRenderer(ctx);
            return value;
        };
        int3 reference = render(0);
        for (uint32_t mask = 1; mask < 8; ++mask)
        {
            int3 value = render(mask);
            // Both filters should agree inside a flat, uniformly lit receiver.
            // Masks 1-4 use a reduced lighting grid, the rest compose at full resolution.
            if (mask <= 4)
                CHECK(value == render(mask, 1, true));
            for (int c = 0; c < 3; ++c)
                CHECK_MSG(reference[c] > 8 && std::abs(value[c] - reference[c]) <= 3,
                          "Probe lighting mask {} channel {}: {} vs {}", mask, c, value[c], reference[c]);
        }
        // A raw native-resolution pair can pack during compose. Keep the lit receiver unchanged.
        CHECK(render(4, 2, false, RasterDenoiser::Raw, 100) == render(4, 2));
        // Auto uses DIRECT for the shadow-only pass, with the ambient term already in the APV base.
        // Screen-space modes and an explicit RELAX override retain the combined path.
        for (uint32_t mask : {4u, 5u, 6u, 7u})
            CHECK(all(lessThanEqual(abs(render(mask, 1, false, RasterDenoiser::Auto) - reference), int3(3))));
        if (FOUNDATION_WITH_NRD)
            CHECK(all(lessThanEqual(abs(render(4, 1, false, RasterDenoiser::RELAX) - reference), int3(3))));
        // Zero-power lights switch the same lit receiver to tiled evaluation.
        int3 shortList = render(0, 2);
        CHECK(shortList.x > reference.x && shortList == render(0, 5));
        gpu.Retire(handle);
    }

    // Two folds in front of a white wall. Constant probe lighting isolates visibility in the diffuse AOV.
    static void CheckGTAO(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box)
    {
        constexpr uint32_t w = 97, h = 81, pan = 24;
        FProbeVolume field;
        field.grid = {{-4, -4, -4}, {4, 4, 4}, {2, 2, 2}};
        CHECK(field.SetFullCoverage());
        field.probes.resize(8);
        for (auto& probe : field.probes)
            probe.rgb[0] = packHalf1x16(1.f);
        ProbeVolumeHandle handle;
        CHECK(gpu.Upload(field, handle) == GPUScene::Result::Ready);
        auto scene = gpu.BeginScene(3, 1, 1);
        scene.instances[0] = {.scale = {6, 5, .1f}, .resourceIndex = box.index};
        for (int i = 0; i < 2; ++i)
            scene.instances[1 + i] = {.transform = {i ? .24f : -.24f, 0, .4f},
                                      .scale = {.4f, 4, .1f}, .resourceIndex = box.index};
        scene.materials[0] = {.baseColorFactor = float4(1), .metallicFactor = 0, .roughnessFactor = 1};
        scene.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
        scene.probeField = handle;
        gpu.EndScene(scene);

        Array<float, w * h> rawCut{};
        Array<float, h> revealed{};
        auto measure = [&](bool denoise, bool temporal, bool fused)
        {
            auto* r = ctx.renderer.get();
            RendererConfig cfg{.viewFlags = {}, .renderExtent = {w, h}};
            cfg.temporalReconstruction = true; // Read FP16 before TAA.
            cfg.rasterDenoiser = !denoise ? RasterDenoiser::Raw :
                                  fused || !FOUNDATION_WITH_NRD ? RasterDenoiser::DIRECT : RasterDenoiser::RELAX;
            cfg.rasterDenoiseTemporal = temporal;
            GTAOConfig ao{.radiusPixels = 18};
            RasterFeature features[] = {GTAOFeature(&ao), {.order = 1, .callback = [](RasterFeatureContext& c, void const*)
            {
                // Force the standalone path while keeping the exact same probe lighting.
                c.gtaoUpsample = kInvalidHandle;
            }}};
            RendererUBO ubo{};
            RendererOutputs out;
            r->BeginSetup();
            auto resources = CreateGPUSceneRendererResources(r, &gpu);
            BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {features, fused ? 1u : 2u});
            CHECK((out.motionVectors != kInvalidHandle) == (denoise && temporal));
            auto readback = Examples_ReadbackColor(r, out.diffuse, cfg.renderExtent, 8);
            r->EndSetup();
            FExampleOrbitCamera camera{.radius = 3, .rot = quat(0, 0, 0, 1)};
            Array<float, w * h> previous{};
            double diff = 0, contact = 0;
            for (uint32_t frame = 0; frame <= pan + 2; ++frame)
            {
                // The back wall at x=26 reprojects behind the left fold. Reveal it without a reset.
                camera.center.x = frame == pan ? .6f : 0.f;
                if (frame == pan + 1) ++ubo.ptDenoiseHistoryEpoch;
                if (frame == pan + 2) ao.intensity = 0;
                gpu.UpdateUBO(ubo);
                Examples_UpdateCameraUBO(ubo, r, camera, cfg);
                Examples_NewFrame(r);
                r->WaitForFrame();
                auto* p = r->DerefResource(readback).Get<RHIBuffer*>()->Map<uint16_t>();
                for (uint32_t i = 0; i < w * h; ++i)
                {
                    float value = unpackHalf1x16(p[4 * i]);
                    CHECK(std::isfinite(value));
                    if (frame >= 8 && frame < pan)
                    {
                        diff += (value - previous[i]) * (value - previous[i]);
                        if (i % w == w / 2) contact += value;
                    }
                    if (frame == pan && i % w == 26)
                    {
                        if (!denoise) revealed[i / w] = value;
                        else CHECK(std::abs(value - revealed[i / w]) < .001f);
                    }
                    if (frame == pan + 1)
                    {
                        if (!denoise) rawCut[i] = value;
                        else CHECK(std::abs(value - rawCut[i]) < .001f);
                    }
                    previous[i] = value;
                }
                // Constant irradiance isolates AO. The odd pixels straddling the slit
                // interpolate adjacent even samples, also on this odd-sized target.
                if (frame == pan + 1)
                {
                    constexpr uint32_t center = (h / 2) * w + w / 2;
                    for (uint32_t i : {center - 1, center + 1})
                    {
                        float midpoint = .5f * (previous[i - 1] + previous[i + 1]);
                        CHECK(std::abs(previous[i] - midpoint) < .001f);
                    }
                }
            }
            double noise = std::sqrt(diff / ((pan - 8) * w * h));
            contact /= (pan - 8) * h;
            float clear = previous[(h / 2) * w + w / 2];
            std::fprintf(stderr, "GTAO denoise %d temporal %d fused %d: frame RMS %.6f, slit %.4f, clear %.4f\n",
                         denoise, temporal, fused, noise, contact, clear);
            CHECK(clear > .1f && contact < clear * .95f);
            Examples_ResetRenderer(ctx);
            return noise;
        };
        double raw = measure(false, true, true);
        double spatial = measure(true, false, true);
        double fused = measure(true, true, true);
        double standalone = measure(true, true, false);
        CHECK(raw > 0 && std::abs(spatial - raw) < 1e-5);
        CHECK(fused < .6 * raw && std::abs(fused - standalone) < 1e-5);
        // Submit direct first, but keep the graphics branch independent until the hit resolve.
        if (auto* r = ctx.renderer.get(); r->IsAsyncComputeEnabled())
        {
            RendererConfig cfg{.viewFlags = ViewFlagsBits::EnableRasterRTShadows |
                                            ViewFlagsBits::EnableRasterRTScreenReflections,
                               .renderExtent = {w, h}};
            cfg.temporalReconstruction = true;
            GTAOConfig ao{};
            RasterFeature features[] = {GTAOFeature(&ao)};
            RendererUBO ubo{};
            RendererOutputs out;
            r->BeginSetup();
            auto resources = CreateGPUSceneRendererResources(r, &gpu);
            BuildRasterRenderGraph(r, &ubo, resources, cfg, out, features);
            Examples_ReadbackColor(r, out.diffuse, cfg.renderExtent, 8);
            r->EndSetup();
            Vector<Renderer::DebugGraphNode> nodes(GLOBAL_ALLOC);
            Vector<Renderer::DebugGraphEdge> edges(GLOBAL_ALLOC);
            r->DbgGetGraph(nodes, edges);
            auto pass = [&](StringView name) -> Renderer::DebugGraphNode const&
            {
                auto it = std::ranges::find_if(nodes, [&](auto const& n) { return n.used && n.name == name; });
                CHECK(it != nodes.end());
                return *it;
            };
            auto const& direct = pass("Raster RT direct lighting");
            auto const& resolve = pass("Raster screen hit lighting resolve");
            CHECK(direct.queue == RHIDeviceQueueType::Compute && resolve.waitOrdinal >= direct.signalOrdinal);
            for (auto name : {"Screen-space linear Hi-Z SPD", "GTAO", "Lighting", "SSR and SSGI Hi-Z trace"})
            {
                auto const& node = pass(name);
                CHECK(node.queue == RHIDeviceQueueType::Graphics && node.ord > direct.ord);
                CHECK(node.waitOrdinal < direct.signalOrdinal);
            }
            Examples_ResetRenderer(ctx);
        }
        gpu.Retire(handle);
    }

    static void CheckRasterHardShadows(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box)
    {
        constexpr Pair<unsigned, bool> modes[] = {{0u, false}, {1u, false}, {1u, true}};
        // A narrow blocker covers the center of each emitter as seen from the middle
        // of the receiver. Both sides of the receiver should stay lit on every frame.
        for (auto type : {kGSLightTypeDirectional, kGSLightTypePoint, kGSLightTypeSpot, kGSLightTypeDisk, kGSLightTypeRect})
        {
            auto t = gpu.BeginScene(2, 1, 2, false);
            t.instances[0] = {.scale = {2, 2, 1}, .resourceIndex = box.index};
            t.instances[1] = {.transform = {.5f, 0, 1}, .scale = {.18f, 2, .025f}, .resourceIndex = box.index};
            t.materials[0] = {.baseColorFactor = float4(1), .metallicFactor = 0, .roughnessFactor = 1};
            t.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
            t.lights[1] = {.flags = type | to_integer(GSLightFlagsBits::UseShadow),
                           .color = float3(1), .power = 2, .position = {1, 0, 1.5f},
                           .direction = normalize(float3(-1, 0, -1)), .params = {.6f, .6f, .4f, 0},
                           .dpdu = {1, 0, 0}, .dpdv = {0, -1, 0}};
            gpu.EndScene(t);
            for (auto [spp, bilinear] : modes)
            {
                auto* r = ctx.renderer.get();
                RendererConfig cfg{.viewFlags = ViewFlagsBits::EnableRasterRTShadows | ViewFlagsBits::ForceRasterHardShadows,
                                   .renderExtent = {64, 64}, .rasterDenoiser = RasterDenoiser::Raw,
                                   .rasterBilinearUpsampling = bilinear,
                                   .rasterShadowScalePercent = 25, .rasterLocalLightSamples = spp};
                RendererUBO ubo{};
                RendererOutputs out;
                r->BeginSetup();
                auto resources = CreateGPUSceneRendererResources(r, &gpu);
                ResourceHandle sceneColor = kInvalidHandle;
                BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {}, spp ? &sceneColor : nullptr);
                CHECK((sceneColor != kInvalidHandle) == (spp != 0));
                auto image = Examples_BuildTonemappingPass(r, &ubo, out, false);
                auto readback = Examples_ReadbackRGBA8(r, image, cfg.renderExtent);
                r->EndSetup();
                FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1)};
                for (int frame = 0; frame < 2; ++frame)
                {
                    gpu.UpdateUBO(ubo);
                    Examples_UpdateCameraUBO(ubo, r, camera, cfg);
                    Examples_NewFrame(r);
                    r->WaitForFrame();
                    auto* row = r->DerefResource(readback).Get<RHIBuffer*>()->Map<uint8_t>() + 4 * 32 * 64;
                    CHECK_MSG(row[4 * 12] > 20 && row[4 * 32] < 4 && row[4 * 52] > 20,
                              "Hard shadow type {} spp {} bilinear {} frame {}: {} {} {}", type, spp, bilinear, frame,
                              row[4 * 12], row[4 * 32], row[4 * 52]);
                }
                Examples_ResetRenderer(ctx);
            }
        }
    }

    static void CheckRasterSunOnlyShadows(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box)
    {
        // All lights sit behind the blocker. Only the chosen directional should go dark.
        struct Case { uint32_t points{1}; bool suns{true}, cast{true}, hard{true}; uint32_t main{1}; };
        constexpr Case cases[] = {{}, {.main = 2}, {.main = 0}, {.main = 3}, {.points = 40, .hard = false},
                                  {.cast = false}, {.suns = false}};
        uint64_t lightsHash{}, rasterKey{}, fogKey{};
        for (auto [points, suns, cast, hard, main] : cases)
        {
            constexpr uint32_t shadow = to_integer(GSLightFlagsBits::UseShadow);
            auto t = gpu.BeginScene(2, 1, 1 + points + (suns ? 2 : 0));
            t.instances[0] = {.scale = {2, 2, 1}, .resourceIndex = box.index};
            t.instances[1] = {.transform = {.5f, 0, 1}, .scale = {.18f, 2, .025f}, .resourceIndex = box.index};
            t.materials[0] = {.baseColorFactor = float4(1), .metallicFactor = 0, .roughnessFactor = 1};
            t.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
            for (uint32_t i = 1; i <= points; ++i)
                t.lights[i] = {.flags = kGSLightTypePoint | shadow, .color = {0, 0, 1}, .power = 2.f / points,
                               .position = {1, 0, 1.5f}, .params = {.1f, 0, 0, 0}};
            if (suns)
            {
                auto& sun = t.lights[points + 1];
                sun = {.flags = kGSLightTypeDirectional | (cast ? shadow : 0u), .color = {1, 0, 0}, .power = 2,
                       .direction = normalize(float3(-1, 0, -1)), .params = {.02f, 0, 0, 0}};
                auto& fill = t.lights[points + 2];
                fill = sun;
                fill.flags |= shadow;
                fill.color = {0, 1, 0};
            }
            t.mainDirectional = main;
            auto result = gpu.EndScene(t);
            auto raster = gpu.GetReprojectionHistoryKey(GPUScene::HistoryDomain::RasterLighting);
            auto fog = gpu.GetReprojectionHistoryKey(GPUScene::HistoryDomain::Froxel);
            if (main == 2)
            {
                CHECK(result.lightsHash == lightsHash);
                CHECK(raster != rasterKey && fog != fogKey);
            }
            lightsHash = result.lightsHash;
            rasterKey = raster;
            fogKey = fog;

            RendererConfig cfg{.viewFlags = ViewFlagsBits::EnableRasterRTShadows | ViewFlagsBits::RasterSunOnlyShadows,
                               .renderExtent = {65, 65}, .rasterDenoiser = RasterDenoiser::Raw, .rasterShadowScalePercent = 100};
            cfg.rasterNEEAT = true;
            if (hard) cfg.viewFlags |= ViewFlagsBits::ForceRasterHardShadows;
            RendererUBO ubo{};
            RendererOutputs out;
            auto* r = ctx.renderer.get();
            r->BeginSetup();
            auto resources = CreateGPUSceneRendererResources(r, &gpu);
            BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
            CHECK(!out.neeATFeedback.IsValid() && !out.neeATExtent.x && !out.neeATExtent.y);
            auto diffuse = Examples_ReadbackColor(r, out.directDiffuse, cfg.renderExtent, 8);
            auto specular = Examples_ReadbackColor(r, out.directSpecular, cfg.renderExtent, 8);
            r->EndSetup();
            for (auto handle : {resources.lightBVHNodeBuffer, resources.lightBVHLightIndexBuffer,
                                resources.lightBVHBitmaskBuffer, resources.lightBVHNodeIndexBuffer})
            {
                auto const& resource = r->GetTrackedResources()[handle];
                CHECK(!resource.hasComputeUsage && !resource.hasGraphicsUsage);
            }
            FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1)};
            gpu.UpdateUBO(ubo);
            CHECK(ubo.rasterMainLight == (suns && main <= 2 ? main : 0u));
            Examples_UpdateCameraUBO(ubo, r, camera, cfg);
            Examples_NewFrame(r);
            r->WaitForFrame();
            constexpr int center = 4 * (32 * 65 + 32);
            auto* rgb = r->DerefResource(diffuse).Get<RHIBuffer*>()->Map<uint16_t>() + center;
            auto* spec = r->DerefResource(specular).Get<RHIBuffer*>()->Map<uint16_t>() + center;
            bool shadowRed = suns && cast && main == 1, shadowGreen = suns && main == 2;
            CHECK(unpackHalf1x16(spec[3]) == (shadowRed || shadowGreen ? 0.f : 1.f));
            CHECK((unpackHalf1x16(rgb[0]) > .1f) == (suns && !shadowRed));
            CHECK((unpackHalf1x16(rgb[1]) > .1f) == (suns && !shadowGreen) && unpackHalf1x16(rgb[2]) > .1f);
            if (suns) CHECK(unpackHalf1x16(rgb[4 * 16]) > .1f && unpackHalf1x16(spec[4 * 16 + 3]) == 1);
            Examples_ResetRenderer(ctx);
        }
    }

    static void CheckSkySampling(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box)
    {
        auto countLit = [&](uint32_t suns, bool enclosed, bool castShadows)
        {
            auto t = gpu.BeginScene(enclosed ? 2 : 1, enclosed ? 2 : 1, suns ? suns + 2 : 1, false);
            t.instances[0] = {.scale = {2, 2, 1}, .resourceIndex = box.index};
            if (enclosed)
            {
                // Shadow rays reach the enclosure from inside its outward-facing triangles.
                t.instances[1] = {.scale = {10, 10, 10}, .materialIndex = 1, .resourceIndex = box.index};
                t.materials[1] = {.baseColorFactor = float4(1), .cullMode = GSCullMode::None};
            }
            t.materials[0] = {.baseColorFactor = float4(1), .metallicFactor = 0, .roughnessFactor = 1};
            t.lights[0] = {.flags = kGSLightTypeEnvironment | to_integer(GSLightFlagsBits::EnvironmentMap) |
                                    (castShadows ? to_integer(GSLightFlagsBits::UseShadow) : 0u),
                           .color = float3(1), .power = suns ? 1.e-6f : 1.f};
            for (uint32_t i = 0; i < suns; ++i)
                t.lights[1 + i] = {.flags = kGSLightTypeDirectional, .color = float3(1), .power = 10000,
                                   .direction = normalize(float3(i ? -.1f : .1f, 0, 1))};
            if (suns)
                t.lights[1 + suns] = {.flags = kGSLightTypePoint, .color = float3(1), .power = 2,
                                      .position = {0, 0, 1.5f}};
            auto tables = gpu.EndScene(t);
            CHECK(tables.lightBVH.distantLightIndices.count == suns);
            CHECK(tables.lightBVH.distantNodes.count == 2 * suns + 1);

            RendererConfig cfg{.renderExtent = {32, 32}};
            cfg.lightSamplerMode = LightSampler::BVH;
            cfg.ptNEEAT = false;
            RendererUBO ubo{};
            ubo.ptMaxBounces = 0;
            ubo.ptSamplesPerPixel = 1;
            auto* r = ctx.renderer.get();
            r->BeginSetup();
            auto resources = CreateGPUSceneRendererResources(r, &gpu);
            RendererOutputs out;
            Example_BuildExampleRenderer(ExampleRenderer::ProgressivePT, r, &ubo, resources, cfg, out);
            auto pixels = Examples_ReadbackColor(r, out.diffuse, cfg.renderExtent, sizeof(float4));
            r->EndSetup();
            FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1)};
            gpu.UpdateUBO(ubo);
            Examples_UpdateCameraUBO(ubo, r, camera, cfg);
            Examples_NewFrame(r);
            r->WaitForFrame();
            auto* color = r->DerefResource(pixels).Get<RHIBuffer*>()->Map<float4>();
            int lit = 0;
            for (int y = 8; y < 24; ++y)
                for (int x = 8; x < 24; ++x)
                    lit += color[y * 32 + x].x > .05f;
            Examples_ResetRenderer(ctx);
            return lit;
        };

        // Direct sky samples respect the same shadow switch as the other lights.
        CHECK(countLit(0, false, true) > 16);
        int enclosedLit = countLit(0, true, true);
        CHECK_MSG(enclosedLit == 0, "Enclosed HDRI: {} of 256 samples lit", enclosedLit);
        CHECK(countLit(0, true, false) > 16);
        // A dim sky must not make a bright sun behind the surface steal local NEE samples.
        for (uint32_t suns : {1u, 2u})
        {
            int lit = countLit(suns, false, true);
            CHECK_MSG(lit >= 250, "Dim HDRI with {} back-facing suns: only {} of 256 samples lit", suns, lit);
        }
    }

    static void CheckDirectComposition(ExampleVulkanContext& ctx, GPUScene& gpu, FExampleOrbitCamera& camera)
    {
        constexpr uint32_t w = 65, h = 63;
        // The diagnostic view materializes both full-resolution radiance textures. Use
        // it as a pixel reference for the fused path, including the odd last row/column.
        for (uint32_t scale : {25u, 50u, 100u})
        {
            Vector<float> expected(GLOBAL_ALLOC);
            for (bool diagnostic : {true, false})
            {
                auto* r = ctx.renderer.get();
                uint32_t channel = 0;
                RendererConfig cfg{.viewFlags = ViewFlagsBits::EnableRasterRTShadows | ViewFlagsBits::ForceRasterHardShadows,
                                   .temporalReconstruction = true, .renderExtent = {w, h},
                                   .rasterDirectDebug = diagnostic ? &channel : nullptr,
                                   .rasterShadowScalePercent = scale, .rasterLocalLightSamples = 0};
                if (scale == 25)
                {
                    cfg.viewFlags |= ViewFlagsBits::EnableRasterRTScreenReflections | ViewFlagsBits::EnableRasterRTScreenIndirect;
                    cfg.rasterReflectionStrength = cfg.rasterIndirectStrength = 0;
                }
                if (scale == 100) cfg.rasterDenoiser = RasterDenoiser::DIRECT;
                RendererUBO ubo{};
                RendererOutputs out;
                ResourceHandle color = kInvalidHandle;
                r->BeginSetup();
                auto resources = CreateGPUSceneRendererResources(r, &gpu);
                BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {}, scale == 50 ? &color : nullptr);
                CHECK((color != kInvalidHandle) == (scale == 50));
                CHECK((out.directDebug != kInvalidHandle) == diagnostic);
                auto d = Examples_ReadbackColor(r, out.diffuse, cfg.renderExtent, 8);
                auto s = Examples_ReadbackColor(r, out.specular, cfg.renderExtent, 8);
                auto combined = color == kInvalidHandle ? kInvalidHandle : Examples_ReadbackColor(r, color, cfg.renderExtent, 8);
                r->EndSetup();
                uint32_t published = 0;
                for (auto const& resource : r->GetTrackedResources())
                    if (resource.name == "Direct diffuse radiance" || resource.name == "Direct specular radiance")
                        ++published;
                CHECK(published == (diagnostic ? 2u : 0u));
                Vector<Renderer::DebugGraphNode> nodes(GLOBAL_ALLOC);
                Vector<Renderer::DebugGraphEdge> edges(GLOBAL_ALLOC);
                r->DbgGetGraph(nodes, edges);
                auto used = [&](StringView name)
                {
                    return std::ranges::any_of(nodes, [&](auto const& n) { return n.used && n.name == name; });
                };
                CHECK(used("DIRECT upsample and compose") == !diagnostic);
                CHECK(used("DIRECT upsample") == diagnostic && used("Raster screen lighting compose") == diagnostic);
                CHECK(!used("NRD RELAX") && !used("Pack raster direct lighting"));
                for (int frame = 0; frame < 3; ++frame)
                {
                    gpu.UpdateUBO(ubo);
                    Examples_UpdateCameraUBO(ubo, r, camera, cfg);
                    Examples_NewFrame(r);
                    r->WaitForFrame();
                }
                float peak = 0, error = 0;
                size_t index = 0;
                for (auto handle : {d, s, combined})
                {
                    if (handle == kInvalidHandle) continue;
                    auto* values = r->DerefResource(handle).Get<RHIBuffer*>()->Map<uint16_t>();
                    for (uint32_t i = 0; i < w * h * 4; ++i)
                    {
                        if (i % 4 == 3) continue;
                        float value = unpackHalf1x16(values[i]);
                        CHECK(std::isfinite(value));
                        peak = std::max(peak, value);
                        if (diagnostic) expected.push_back(value);
                        else error = std::max(error, std::abs(value - expected[index++]));
                    }
                }
                CHECK(peak > .05f && (diagnostic || index == expected.size()));
                // The separate path rounds direct light to FP16 before adding it to the base.
                CHECK_MSG(error < .002f, "DIRECT scale {} maximum error {}", scale, error);
                if (!diagnostic)
                    std::fprintf(stderr, "DIRECT fused scale %u maximum error %.7f\n", scale, error);
                Examples_ResetRenderer(ctx);
            }
        }
    }

    // A red sun and a blue point light must retain their energy at every sample count.
    static void CheckDirectReconstruction(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box)
    {
        constexpr uint32_t w = 65, h = 63;
        constexpr auto shadows = to_integer(GSLightFlagsBits::UseShadow);
        FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1)};
        auto setSun = [&](float angle, float power = 1.f, ProbeVolumeHandle field = {})
        {
            auto scene = gpu.BeginScene(1, 1, 3, false);
            scene.instances[0] = {.scale = {2, 2, 1}, .resourceIndex = box.index};
            scene.materials[0] = {.baseColorFactor = float4(.55f, .35f, .75f, 1), .metallicFactor = .2f, .roughnessFactor = .55f};
            scene.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
            scene.lights[1] = {.flags = kGSLightTypeDirectional | shadows, .color = {1, 0, 0}, .power = power,
                               .direction = {sin(angle), 0, -cos(angle)}};
            scene.lights[2] = {.flags = kGSLightTypePoint | shadows, .color = {0, 0, 1}, .power = 1,
                               .position = {0, 0, 2}};
            scene.probeField = field;
            return gpu.EndScene(scene).probeHash;
        };
        setSun(0);
        CheckDirectComposition(ctx, gpu, camera);
        float3 reference{};
        constexpr auto ssr = ViewFlagsBits::EnableRasterRTScreenReflections;
        constexpr auto ssgi = ViewFlagsBits::EnableRasterRTScreenIndirect;
        struct Case { uint32_t spp, scale; ViewFlags screen{}; uint32_t giScale{75}; bool bypass{}; };
        const Case cases[] = {
            {0, 100, {}, 75, true}, {1, 100, {}, 75, true}, {1, 100}, {2, 50}, {4, 25}, {0, 100},
            {2, 50, ssr | ssgi}, {2, 50, ssr}, {2, 50, ssgi}, {2, 50, ssr, 100}, {2, 50, ssgi, 100}};
        for (auto [spp, scale, screen, giScale, bypass] : cases)
        {
            auto* r = ctx.renderer.get();
            uint32_t channel = 0;
            RendererConfig cfg{.viewFlags = ViewFlagsBits::EnableRasterRTShadows | ViewFlagsBits::ForceRasterHardShadows | screen,
                               .renderExtent = {w, h}};
            cfg.temporalReconstruction = true; // Read the composed HDR AOVs in FP16.
            cfg.rasterDenoiser = RasterDenoiser::DIRECT;
            cfg.rasterDenoiseTemporal = cfg.rasterDirectSpatial = !bypass;
            cfg.rasterShadowScalePercent = scale;
            cfg.rasterLocalLightSamples = spp;
            cfg.rasterNEEAT = true;
            cfg.rasterDirectDebug = &channel;
            cfg.rasterGIScalePercent = giScale;
            RendererUBO ubo{};
            ubo.neeATCandidates = spp == 4 ? 3u : 1u;
            RendererOutputs out;
            r->BeginSetup();
            auto resources = CreateGPUSceneRendererResources(r, &gpu);
            BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
            CHECK(out.directDebug != kInvalidHandle && out.motionVectors != kInvalidHandle);
            CHECK(out.neeATFeedback.IsValid() == (spp > 0));
            auto debug = Examples_ReadbackColor(r, out.directDebug, cfg.renderExtent, 8);
            auto diffuse = Examples_ReadbackColor(r, out.diffuse, cfg.renderExtent, 8);
            auto specular = Examples_ReadbackColor(r, out.specular, cfg.renderExtent, 8);
            r->EndSetup();
            const bool reflections = screen & ssr, indirect = screen & ssgi;
            bool filteredD = false, filteredS = false, rawD = false, rawS = false;
            for (auto const& resource : r->GetTrackedResources())
            {
                filteredD |= resource.name == "RELAX Diffuse";
                filteredS |= resource.name == "RELAX Specular";
                rawD |= resource.name == "Raster diffuse radiance and hit distance";
                rawS |= resource.name == "Raster glossy radiance and hit distance";
            }
            CHECK(filteredD == (FOUNDATION_WITH_NRD && indirect));
            CHECK(filteredS == (FOUNDATION_WITH_NRD && reflections));
            CHECK(rawD == (indirect || (!FOUNDATION_WITH_NRD && reflections)));
            CHECK(rawS == (reflections || (!FOUNDATION_WITH_NRD && indirect)));
            // Directional and local lights share the same budget. At 1 spp a raw
            // pixel sees one color, so compare mean energy against tiled lighting.
            constexpr uint32_t patchRadius = 16, warmup = 16, frames = 8;
            auto read = [&](ResourceHandle buffer, uint32_t radius = 0)
            {
                auto* data = r->DerefResource(buffer).Get<RHIBuffer*>()->Map<uint16_t>();
                float3 sum{};
                for (uint32_t y = h / 2 - radius; y <= h / 2 + radius; ++y)
                    for (uint32_t x = w / 2 - radius; x <= w / 2 + radius; ++x)
                    {
                        auto* p = data + 4 * (y * w + x);
                        sum += float3(unpackHalf1x16(p[0]), unpackHalf1x16(p[1]), unpackHalf1x16(p[2]));
                    }
                uint32_t side = 2 * radius + 1;
                return sum / float(side * side);
            };
            auto render = [&](uint32_t mode)
            {
                channel = mode;
                gpu.UpdateUBO(ubo);
                Examples_UpdateCameraUBO(ubo, r, camera, cfg);
                Examples_NewFrame(r);
                r->WaitForFrame();
                float3 value = read(debug);
                CHECK(std::isfinite(value.x + value.y + value.z));
                return value;
            };
            if (bypass && !spp)
            {
                render(3);
                reference = read(debug, patchRadius);
                CHECK(reference.x > .1f && reference.z > .02f);
            }
            if (bypass && spp == 1)
            {
                float3 raw = render(3);
                CHECK((raw.x > 0) != (raw.z > 0));
            }
            float3 energy{};
            for (uint32_t frame = 0; frame < warmup + frames; ++frame)
            {
                float3 value = render(0);
                float3 composed = read(diffuse) + read(specular);
                if (frame >= warmup) energy += read(debug, patchRadius) / float(frames);
                if (frame >= 4)
                {
                    CHECK_MSG(length(composed - value) < .005f, "Direct compose spp {} SSR {} SSGI {} got {} {} expected {} {}",
                              spp, reflections, indirect, composed.x, composed.z, value.x, value.z);
                }
            }
            CHECK_MSG(length(energy - reference) < .012f, "Direct spp {} scale {} expected {} {} got {} {}",
                      spp, scale, reference.x, reference.z, energy.x, energy.z);
            if (!bypass)
            {
                auto age = render(11);
                CHECK_MSG(std::abs(age.x * 32 - (warmup + frames + 1)) < .1f, "History age {} at {} spp", age.x * 32, spp);
                for (uint32_t mode = 1; mode <= 14; ++mode)
                {
                    float3 value = render(mode);
                    if (mode == 5) CHECK(value.y > .99f);
                    if (mode == 6) CHECK(length(value) < .01f);
                    if (mode == 13) CHECK(value.y > .7f && value.x < .2f);
                    if (mode >= 7) CHECK(all(lessThanEqual(value, float3(1))));
                }
                if (reflections && indirect)
                {
                    // This graph runs DIRECT and raster RELAX together in NRD builds.
                    auto strict = gpu.GetReprojectionHistoryKey();
                    setSun(.0001f);
                    CHECK(gpu.GetReprojectionHistoryKey() != strict);
                    CHECK(render(11).x * 32 == 32);
                    setSun(.0021f);
                    CHECK(render(11).x * 32 == 5);
                    CHECK(render(11).x * 32 == 6);
                    setSun(.02f);
                    CHECK(render(11).x * 32 == 1);
                    CHECK(render(11).x * 32 == 2);
                    setSun(.02f, 2);
                    CHECK(render(11).x * 32 == 1);
                    setSun(0);
                    std::fprintf(stderr, "Direct sun motion, stationary recovery, cut and power edit passed\n");
                }
                ++ubo.ptDenoiseHistoryEpoch;
                CHECK(render(11).x <= 1.01f / 32);
                ++ubo.ptDenoiseHistoryEpoch;
                CHECK(length(render(13) - float3(.35f)) < .002f);
            }
            std::fprintf(stderr, "Direct spp %u scale %u SSR %d SSGI %d GI scale %u bypass %d passed\n",
                         spp, scale, reflections, indirect, giScale, bypass);
            Examples_ResetRenderer(ctx);
        }

        // Sun transfer must still refresh the probe atlas on sub-threshold motion.
        FProbeVolume field;
        field.grid = {{-2, -2, -2}, {2, 2, 2}, {2, 2, 2}};
        CHECK(field.SetFullCoverage());
        field.probes.resize(8);
        field.transfer.resize(8);
        field.sun.resize(8);
        field.sunCenter = {0, 0, -1};
        field.sunTangent = {1, 0, 0};
        field.sunHalfArc = 1;
        ProbeVolumeHandle handle;
        CHECK(gpu.Upload(field, handle) == GPUScene::Result::Ready);
        auto atlas = setSun(0, 1, handle);
        auto key = gpu.GetReprojectionHistoryKey(GPUScene::HistoryDomain::RasterLighting);
        CHECK(setSun(.001f, 1, handle) != atlas);
        CHECK(gpu.GetReprojectionHistoryKey(GPUScene::HistoryDomain::RasterLighting) == key);
        setSun(0);
        gpu.Retire(handle);
        std::fprintf(stderr, "Direct sun transfer history passed\n");
    }

    static void CheckAreaLightHistory(GPUScene& gpu, GeometryHandle box)
    {
        for (auto type : {kGSLightTypeRect, kGSLightTypeDisk})
        {
            auto submit = [&](float width, float power, bool rotated)
            {
                auto t = gpu.BeginScene(1, 1, 2);
                t.instances[0] = {.scale = float3(1), .resourceIndex = box.index};
                t.materials[0] = {.baseColorFactor = float4(1)};
                t.lights[0] = {.flags = kGSLightTypeEnvironment};
                auto u = rotated ? float3(0, 1, 0) : float3(1, 0, 0);
                t.lights[1] = {.flags = type, .color = float3(1), .power = power, .position = {0, 0, 3},
                               .direction = {0, 0, -1}, .params = {width, 1, 0, 0},
                               .dpdu = type == kGSLightTypeRect ? u * width : u,
                               .dpdv = cross(float3(0, 0, -1), u)};
                return gpu.EndScene(t).lightsHash;
            };
            auto original = submit(1, 1, false);
            auto key = gpu.GetReprojectionHistoryKey();
            auto rotated = submit(1, 1, true);
            CHECK(rotated != original && gpu.GetReprojectionHistoryKey() == key);
            // One ULP of basis-length error also affects area-normalized power.
            float width = std::nextafter(1.f, 2.f);
            CHECK(submit(width, 1 / width, true) != rotated);
            CHECK(gpu.GetLight(1).params.x == width && gpu.GetReprojectionHistoryKey() == key);
            submit(1.25f, 1, true);
            CHECK(gpu.GetReprojectionHistoryKey() != key);
            key = gpu.GetReprojectionHistoryKey();
            submit(1.25f, 2, true);
            CHECK(gpu.GetReprojectionHistoryKey() != key);
        }
        std::fprintf(stderr, "Direct area light rotation, size and power history passed\n");
    }

    static void CheckDirectOcclusion(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box)
    {
        // Move two point lights behind a fixed blocker without invalidating geometry history.
        auto setLights = [&](float red, float blue)
        {
            auto t = gpu.BeginScene(2, 1, 3, false);
            t.instances[0] = {.scale = {2, 2, 1}, .resourceIndex = box.index};
            t.instances[1] = {.transform = {.5f, 0, 1}, .scale = {.28f, 2, .025f}, .resourceIndex = box.index};
            t.materials[0] = {.baseColorFactor = float4(1), .metallicFactor = .8f, .roughnessFactor = .42f};
            t.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
            for (int i = 0; i < 2; ++i)
                t.lights[i+1] = {.flags = kGSLightTypePoint | to_integer(GSLightFlagsBits::UseShadow),
                                 .color = i ? float3(0, 0, 1) : float3(1, 0, 0), .power = i ? 2.f : 4.f,
                                 .position = {i ? blue : red, 0, 1.5f}};
            gpu.EndScene(t);
        };
        setLights(-1, 1);
        auto* r = ctx.renderer.get();
        uint32_t channel = 0;
        RendererConfig cfg{.viewFlags = ViewFlagsBits::EnableRasterRTShadows | ViewFlagsBits::ForceRasterHardShadows,
                           .renderExtent = {65, 65}, .rasterDenoiser = RasterDenoiser::DIRECT, .rasterDirectDebug = &channel,
                           .rasterShadowScalePercent = 100, .rasterLocalLightSamples = 0};
        RendererUBO ubo{};
        RendererOutputs out;
        r->BeginSetup();
        auto resources = CreateGPUSceneRendererResources(r, &gpu);
        BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
        auto debug = Examples_ReadbackColor(r, out.directDebug, cfg.renderExtent, 8);
        r->EndSetup();
        FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1)};
        auto render = [&](uint32_t mode)
        {
            channel = mode;
            gpu.UpdateUBO(ubo);
            Examples_UpdateCameraUBO(ubo, r, camera, cfg);
            Examples_NewFrame(r);
            r->WaitForFrame();
            auto* p = r->DerefResource(debug).Get<RHIBuffer*>()->Map<uint16_t>() + 4 * (32 * 65 + 32);
            return float3(unpackHalf1x16(p[0]), unpackHalf1x16(p[1]), unpackHalf1x16(p[2]));
        };
        for (int i = 0; i < 10; ++i) CHECK(render(0).x > .03f);
        setLights(1, -1);
        auto swapped = render(0);
        CHECK_MSG(swapped.x < .01f && swapped.z > .015f, "Moving lights red {} blue {}", swapped.x, swapped.z);
        CHECK(render(11).x * 32 > 10);
        setLights(1, 1);
        CHECK(length(render(0)) < .01f);
        CHECK(render(5).y > .99f); // Observed black, never interpreted as a hole.
        CHECK(render(11).x * 32 > 13);
        std::fprintf(stderr, "Direct moving lights, valid black and retained geometry history passed\n");
        Examples_ResetRenderer(ctx);
    }

    // For two coincident red and blue lights, uniform stratification at 2/4 spp
    // must reproduce the tiled sum on every frame. At 1 spp measure the error
    // of an eight-frame average against the known 50/50 split.
    static void CheckDirectSampling(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box)
    {
        constexpr uint32_t width = 64, frames = 64, window = 8;
        auto scene = gpu.BeginScene(1, 1, 3, false);
        scene.instances[0] = {.scale = {2, 2, 1}, .resourceIndex = box.index};
        scene.materials[0] = {.baseColorFactor = float4(1), .metallicFactor = 0, .roughnessFactor = 1};
        scene.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
        for (int i = 0; i < 2; ++i)
            scene.lights[1 + i] = {.flags = kGSLightTypePoint | to_integer(GSLightFlagsBits::UseShadow),
                                   .color = i ? float3(1, 0, 0) : float3(0, 0, 1), .power = 1, .position = {0, 0, 2}};
        gpu.EndScene(scene);
        FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1)};
        float reference[width * width]{};
        double error[2]{};
        for (bool stbn : {false, true})
        for (uint32_t spp : {0u, 1u, 2u, 4u})
        {
            if (stbn && !spp) continue;
            auto* r = ctx.renderer.get();
            RendererConfig cfg{.viewFlags = ViewFlagsBits::EnableRasterRTShadows, .renderExtent = {width, width}};
            cfg.temporalReconstruction = true;
            cfg.rasterDenoiser = RasterDenoiser::Raw;
            cfg.rasterShadowScalePercent = 100;
            cfg.rasterLightSampler = LightSampler::Uniform;
            cfg.rasterNEEAT = false;
            cfg.rasterLocalLightSamples = spp;
            cfg.rasterLightSTBN = stbn;
            RendererUBO ubo{};
            RendererOutputs out;
            r->BeginSetup();
            auto resources = CreateGPUSceneRendererResources(r, &gpu);
            BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
            auto pixels = Examples_ReadbackColor(r, out.directDiffuse, cfg.renderExtent, 8);
            r->EndSetup();
            float block[width * width]{};
            double mean = 0;
            for (uint32_t frame = 0; frame < (spp == 1 ? frames : 2); ++frame)
            {
                gpu.UpdateUBO(ubo);
                Examples_UpdateCameraUBO(ubo, r, camera, cfg);
                Examples_NewFrame(r);
                r->WaitForFrame();
                auto* data = r->DerefResource(pixels).Get<RHIBuffer*>()->Map<uint16_t>();
                for (uint32_t i = 0; i < width * width; ++i)
                {
                    float red = unpackHalf1x16(data[4 * i]), blue = unpackHalf1x16(data[4 * i + 2]);
                    if (!spp) reference[i] = red;
                    CHECK(red + blue > 0 && std::abs(red + blue - 2 * reference[i]) < .001f);
                    if (spp != 1)
                    {
                        CHECK(std::abs(red - blue) < .001f);
                        continue;
                    }
                    float fraction = red / (red + blue);
                    mean += fraction / (width * width * frames);
                    block[i] += (fraction - .5f) / window;
                    if ((frame + 1) % window == 0)
                    {
                        error[stbn] += block[i] * block[i] / (width * width * (frames / window));
                        block[i] = 0;
                    }
                }
            }
            if (spp == 1)
            {
                std::fprintf(stderr, "Direct uniform %-4s red fraction %.6f RMSE8 %.6f\n",
                             stbn ? "STBN" : "PCG", mean, std::sqrt(error[stbn]));
                CHECK(std::abs(mean - .5) < .01);
            }
            Examples_ResetRenderer(ctx);
        }
        CHECK(error[1] < error[0]);
    }

    // A blocker hides half the colored local lights. Compare the same pixels, frames,
    // sample sequence and guide with each filter. Remove each pixel's own DC term.
    static void CheckDirectNoise(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box)
    {
        auto scene = gpu.BeginScene(2, 1, 17, false);
        scene.instances[0] = {.scale = {2, 2, 1}, .resourceIndex = box.index};
        scene.instances[1] = {.transform = {.5f, 0, 1}, .scale = {.32f, 2, .025f}, .resourceIndex = box.index};
        scene.materials[0] = {.baseColorFactor = float4(.7f, .5f, .85f, 1), .metallicFactor = .2f, .roughnessFactor = .55f};
        scene.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
        for (int i = 0; i < 16; ++i)
            scene.lights[1 + i] = {.flags = kGSLightTypePoint | to_integer(GSLightFlagsBits::UseShadow),
                .color = i & 1 ? float3(.1f, .3f, 1) : float3(1, .35f, .05f), .power = .5f,
                .position = {i < 8 ? -1.f : 1.f, (float(i % 8) - 3.5f) * .17f, 1.5f}, .params = {.08f, 0, 0, 0}};
        gpu.EndScene(scene);
        constexpr const char* modes[]{"Raw", "RELAX", "Temporal", "Hybrid", "Sampling", "Observed"};
        struct Case { unsigned mode, spp; bool stbn; unsigned candidates{1}; };
        constexpr Case cases[] = {
            {0, 1, true}, {1, 1, true}, {2, 1, true}, {3, 1, true}, {4, 1, true}, {5, 1, true},
            {0, 1, false}, {3, 1, false}, {0, 2, false}, {3, 2, false}, {0, 4, false}, {3, 4, false},
            {0, 2, true}, {3, 2, true}, {0, 4, true}, {3, 4, true},
            {1, 1, false}, {1, 2, false}, {1, 4, false}, {1, 2, true}, {1, 4, true},
            {0, 4, true, 4},
        };
        double reference = 0, rawVariance = 0, unitVariance[2]{}, hybridVariance[2]{};
        for (auto [mode, spp, stbn, candidates] : cases)
        {
            if (mode == 1 && !FOUNDATION_WITH_NRD) continue;
            auto* r = ctx.renderer.get();
            RendererConfig cfg{.viewFlags = ViewFlagsBits::EnableRasterRTShadows, .renderExtent = {65, 65}};
            cfg.temporalReconstruction = true;
            cfg.rasterDenoiser = mode == 0 ? RasterDenoiser::Raw :
                                  mode == 1 ? RasterDenoiser::RELAX : RasterDenoiser::DIRECT;
            cfg.rasterDirectSpatial = mode >= 3;
            cfg.rasterDirectConfidence = mode >= 3 ? mode - 3 : 0;
            cfg.rasterShadowScalePercent = 100;
            cfg.rasterLocalLightSamples = spp;
            cfg.rasterLightSTBN = stbn;
            cfg.rasterNEEAT = true;
            RendererUBO ubo{};
            ubo.neeATCandidates = candidates;
            RendererOutputs out;
            r->BeginSetup();
            auto resources = CreateGPUSceneRendererResources(r, &gpu);
            BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
            CHECK(out.directDebug == kInvalidHandle && out.neeATFeedback.IsValid());
            auto d = Examples_ReadbackColor(r, out.diffuse, cfg.renderExtent, 8);
            auto s = Examples_ReadbackColor(r, out.specular, cfg.renderExtent, 8);
            r->EndSetup();
            FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1)};
            // The variance of eight-frame averages also measures temporal correlation.
            constexpr int frames = 64, window = 8, count = 16 * 16 * 3;
            double means[count]{}, block[count]{}, mean = 0, variance = 0, blockVariance = 0;
            for (int frame = -12; frame < frames; ++frame)
            {
                gpu.UpdateUBO(ubo);
                Examples_UpdateCameraUBO(ubo, r, camera, cfg);
                Examples_NewFrame(r);
                r->WaitForFrame();
                if (frame < 0) continue;
                auto* diffuse = r->DerefResource(d).Get<RHIBuffer*>()->Map<uint16_t>();
                auto* specular = r->DerefResource(s).Get<RHIBuffer*>()->Map<uint16_t>();
                for (int i = 0; i < count; ++i)
                {
                    int pixel = (24 + i / 48) * 65 + 24 + i / 3 % 16;
                    int k = pixel * 4 + i % 3;
                    double sample = unpackHalf1x16(diffuse[k]) + unpackHalf1x16(specular[k]);
                    means[i] += sample / frames;
                    variance += (sample * sample) / (frames * count);
                    block[i] += sample / window;
                    if ((frame + 1) % window == 0)
                    {
                        blockVariance += block[i] * block[i] / (frames / window * count);
                        block[i] = 0;
                    }
                }
            }
            for (auto v : means)
            {
                mean += v / count;
                variance -= v * v / count;
                blockVariance -= v * v / count;
            }
            std::fprintf(stderr, "Direct 16 lights %-9s %u spp %-4s M=%u mean %.6f variance %.8f variance8 %.8f\n",
                         modes[mode], spp, stbn ? "STBN" : "PCG", candidates, mean, variance, blockVariance);
            CHECK(std::isfinite(variance) && std::isfinite(blockVariance) && mean > 0);
            if (!reference) reference = mean;
            if (mode != 1) CHECK(std::abs(mean - reference) < .1 * reference);
            if (mode == 0)
            {
                rawVariance = variance;
                if (spp == 1) unitVariance[stbn] = variance;
                else CHECK(variance < .8 * unitVariance[stbn]);
            }
            if (mode >= 2) CHECK(variance < .6 * rawVariance);
            if (mode == 3)
            {
                if (spp == 1) hybridVariance[stbn] = variance;
                else CHECK(variance < .85 * hybridVariance[stbn]);
            }
            Examples_ResetRenderer(ctx);
        }
    }

    void CheckDirect(ExampleVulkanContext& ctx)
    {
        GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, {});
        auto box = Upload(gpu, Examples_MakeBoxMesh(1));
        gpu.Join();
        CheckProbeLighting(ctx, gpu, box);
        CheckGTAO(ctx, gpu, box);
        CheckDirectReconstruction(ctx, gpu, box);
        CheckAreaLightHistory(gpu, box);
        CheckDirectOcclusion(ctx, gpu, box);
        CheckDirectSampling(ctx, gpu, box);
        CheckDirectNoise(ctx, gpu, box);
    }

    static void CheckLightFeedback(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box)
    {
        auto t = gpu.BeginScene(2, 1, 3, false);
        t.instances[0] = {.scale = {2, 2, 1}, .resourceIndex = box.index};
        t.instances[1] = {.transform = {.5f, 0, 1}, .scale = {.34f, 2, .025f}, .resourceIndex = box.index};
        t.materials[0] = {.baseColorFactor = float4(1), .metallicFactor = 0, .roughnessFactor = 1};
        t.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
        for (int i = 1; i <= 2; ++i)
            t.lights[i] = {.flags = kGSLightTypePoint | to_integer(GSLightFlagsBits::UseShadow),
                           .color = float3(1), .power = 2, .position = {i == 1 ? -1.f : 1.f, 0, 1.5f},
                           .params = {.1f, 0, 0, 0}};
        gpu.EndScene(t);
        for (auto kind : {ExampleRenderer::Raster, ExampleRenderer::ProgressivePT, ExampleRenderer::RealtimePT})
        for (auto spatial : {LightSampler::Uniform, LightSampler::BVH})
        {
            // Sweep the individual additions on progressive BVH. Also check the
            // old fixed grid and the combined path on every backend.
            bool sweep = IsProgressivePT(kind) && spatial == LightSampler::BVH;
            double mean[8]{}, variance[8]{};
            for (int guided = 0; guided <= 7; ++guided)
            {
                auto* r = ctx.renderer.get();
                RendererConfig cfg{.viewFlags = ViewFlagsBits::EnableRasterRTShadows, .renderExtent = {65, 65}};
                if (kind == ExampleRenderer::RealtimePT) cfg.ptSampler = PTSampler::PCG;
                cfg.lightSamplerMode = cfg.rasterLightSampler = spatial;
                cfg.ptNEEAT = cfg.rasterNEEAT = guided != 0;
                cfg.ptShaderExecutionReordering = spatial == LightSampler::BVH;
                cfg.ptSharc = cfg.ptDenoise = false;
                cfg.rasterDenoiser = RasterDenoiser::Raw;
                cfg.rasterShadowScalePercent = 100;
                cfg.rasterLocalLightSamples = 1;
                RendererUBO ubo{};
                if (!sweep && guided > 2 && guided < 7) continue;
                if (guided >= 2)
                {
                    ubo.neeATJitter = guided >= 3;
                    ubo.neeATTopUp = guided >= 4;
                    ubo.neeATDenseFeedback = guided >= 5;
                    ubo.neeATIndependentRNG = guided >= 6;
                    ubo.neeATCandidates = guided >= 7 ? 4 : 1;
                    ubo.neeATHistoryShare = .75f;
                    ubo.neeATMinSamples = 2;
                    ubo.neeATWeightExponent = .5f;
                }
                // Exercise both terminal NEE and the complementary light-hit MIS path.
                ubo.ptMaxBounces = spatial == LightSampler::BVH ? 1 : 0;
                ubo.ptSamplesPerPixel = 1;
                RendererOutputs out;
                r->BeginSetup();
                auto resources = CreateGPUSceneRendererResources(r, &gpu);
                Example_BuildExampleRenderer(kind, r, &ubo, resources, cfg, out);
                CHECK(out.neeATFeedback.IsValid() == (guided != 0));
                if (guided) CHECK(out.neeATExtent.x == 65 && out.neeATExtent.y == 65);
                auto pixels = Examples_ReadbackColor(r, IsRaster(kind) ? out.directDiffuse : out.diffuse,
                                                      cfg.renderExtent, IsProgressivePT(kind) ? 16 : 8);
                r->EndSetup();
                FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1)};
                double prior[256]{}, pixelMean[256]{};
                for (int frame = 0; frame < 33; ++frame)
                {
                    gpu.UpdateUBO(ubo);
                    Examples_UpdateCameraUBO(ubo, r, camera, cfg);
                    Examples_NewFrame(r);
                    r->WaitForFrame();
                    auto* buffer = r->DerefResource(pixels).Get<RHIBuffer*>();
                    auto* bytes = buffer->Map<uint8_t>();
                    for (int i = 0; i < 256; ++i)
                    {
                        int idx = (24 + i / 16) * 65 + 24 + i % 16;
                        double sample = IsProgressivePT(kind) ? reinterpret_cast<float*>(bytes)[4 * idx] :
                            glm::unpackHalf1x16(reinterpret_cast<uint16_t*>(bytes)[4 * idx]);
                        if (IsProgressivePT(kind))
                        {
                            double sum = sample * (frame + 1);
                            sample = sum - prior[i];
                            prior[i] = sum;
                        }
                        if (frame == 0) continue;
                        pixelMean[i] += sample / 32;
                        variance[guided] += sample * sample / (32 * 256);
                    }
                    ++ubo.accumulatedFrames;
                }
                // Remove each pixel's own DC term so gradients do not count as noise.
                for (double value : pixelMean)
                {
                    mean[guided] += value / 256;
                    variance[guided] -= value * value / 256;
                }
                constexpr const char* modes[] = {"off", "default", "fixed", "+jitter", "+top-up", "+dense", "+PCG", "+WRS4"};
                std::fprintf(stderr, "NEE-AT %s %s %s mean %.5f variance %.5f\n",
                             IsRaster(kind) ? "Raster" : IsProgressivePT(kind) ? "Progressive" : "Realtime",
                             spatial == LightSampler::Uniform ? "Uniform" : "LightBVH", modes[guided],
                             mean[guided], variance[guided]);
                CHECK(mean[0] > 0 && std::abs(mean[0] - mean[guided]) < .07 * mean[0]);
                Examples_ResetRenderer(ctx);
            }
            CHECK(variance[1] < .8 * variance[0] && variance[2] < .8 * variance[1]);
        }
    }

    static void CheckPackedTAA(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box)
    {
        if (!ctx.device->GetCapabilities().packedHDRStorage)
            return;
        auto setEmission = [&](float value)
        {
            auto t = gpu.BeginScene(1, 1, 1, false);
            t.instances[0] = {.resourceIndex = box.index};
            t.materials[0] = {.baseColorFactor = float4(1), .emissiveFactor = float3(value)};
            t.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
            gpu.EndScene(t);
        };
        setEmission(.25f);
        auto* r = ctx.renderer.get();
        RendererConfig cfg{.viewFlags = {}, .renderExtent = {64, 64}};
        RendererUBO ubo{};
        RendererOutputs out;
        TAAConfig taa{.historyWeight = .99f, .neighborhoodClamp = false};
        RasterFeature features[] = {TAAFeature(&taa)};
        r->BeginSetup();
        auto resources = CreateGPUSceneRendererResources(r, &gpu);
        BuildRasterRenderGraph(r, &ubo, resources, cfg, out, features);
        CHECK(out.aovFormat == RHIResourceFormat::B10G11R11Ufloat);
        // Raw copy of one 32-bit texel per pixel.
        auto readback = Examples_ReadbackRGBA8(r, out.diffuse, cfg.renderExtent);
        r->EndSetup();
        FExampleOrbitCamera camera{.radius = 1.f, .rot = quat(0, 0, 0, 1)};
        auto draw = [&](uint32_t age)
        {
            gpu.UpdateUBO(ubo);
            Examples_UpdateCameraUBO(ubo, r, camera, cfg);
            ubo.accumulatedFrames = age;
            Examples_NewFrame(r);
            r->WaitForFrame();
            auto pixels = r->DerefResource(readback).Get<RHIBuffer*>()->Map<uint32_t>();
            double sum = 0;
            for (int y = 16; y < 48; ++y)
                for (int x = 16; x < 48; ++x)
                    sum += glm::unpackF2x11_1x10(pixels[y * 64 + x]).z;
            return sum / 1024;
        };
        CHECK(draw(0) == .25);
        setEmission(.75f);
        CHECK(draw(1) == .5);
        CHECK(std::abs(draw(2) - 7.0 / 12) < .002);
        // After a cut, a one-ULP change in blue must accumulate even when
        // each individual update is smaller than the packed history step.
        setEmission(1.f / 1024);
        CHECK(draw(0) == 1.0 / 1024);
        setEmission(33.f / 32768);
        for (uint32_t age = 1; age < 32; ++age)
            draw(age);
        double steps = draw(32) * 32768 - 32;
        CHECK_MSG(steps > .9 && steps <= 1, "Packed TAA advanced {} blue steps", steps);
        Examples_ResetRenderer(ctx);
    }

    // Both fixtures and the floor stay in place. Check the receiving surface
    // under each active emitter, with and without mesh-light clusters.
    static void CheckEmissivePlacement(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box)
    {
        ProbeBakeSettings cfg{.grid = {{-2.625f, -.5f, -1.125f}, {2.625f, 1.3f, 1.125f}, {8, 4, 4}},
                              .samples = 64, .bounces = 0, .adaptive = true,
                              .precomputeRadianceTransfer = false, .surfaceCache = false, .subdivisionLevels = 2};
        for (int side : {-1, 1})
            for (bool clusters : {false, true})
            {
                auto t = gpu.BeginScene(3, 3, 1, false);
                t.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
                t.instances[0] = {.transform = {0, -.1f, 0}, .scale = {8, .2f, 4}, .resourceIndex = box.index};
                t.materials[0] = {.baseColorFactor = {1, 1, 1, 1}, .roughnessFactor = 1};
                for (uint32_t i = 1; i <= 2; ++i)
                {
                    int sign = i == 1 ? -1 : 1;
                    t.instances[i] = {.transform = {sign * 1.6f, .4f, 0}, .scale = {.65f, .2f, .65f},
                                      .materialIndex = i, .resourceIndex = box.index};
                    t.materials[i] = {.baseColorFactor = {0, 0, 0, 1}, .emissiveFactor = float3(sign == side ? 8 : 0)};
                }
                GPUSceneUpdateFlags flags{};
                if (clusters)
                    flags = kDefaultGPUSceneUpdateFlags;
                auto tables = gpu.EndScene(t, flags);
                CHECK(bool(tables.emissiveClusters.count) == clusters);
                FProbeVolume v;
                String error;
                CHECK(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, cfg, v, error));
                CHECK(v.Valid() && !v.children.empty());
                uint32_t parent = v.cells[v.BaseCellAt({side < 0 ? 1u : 5u, 0u, 1u})];
                CHECK(parent != ~0u);
                CHECK(v.children[27 * parent + 1 + 3 * 2 + 9] != ~0u);
            }
    }

    // A visible sky and a relightable black sky should both give detail to each lip.
    static void CheckSkyLipPlacement(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box)
    {
        for (bool relightable : {false, true})
        {
            auto t = gpu.BeginScene(3, 1, 1, false);
            t.lights[0] = {.flags = kGSLightTypeEnvironment, .color = float3(1), .power = relightable ? 0.f : 1.f};
            t.materials[0] = {.baseColorFactor = float4(1), .roughnessFactor = 1};
            t.instances[0] = {.transform = {0, -.25f, 0}, .scale = {16, .3f, 16}, .resourceIndex = box.index};
            for (int side : {-1, 1})
                t.instances[side < 0 ? 1 : 2] = {.transform = {side * 4.15f, 2.4f, 0}, .scale = {7.7f, .3f, 16},
                                                 .resourceIndex = box.index};

            gpu.EndScene(t);
            ProbeBakeSettings cfg{.grid = {{-4, 0, -4}, {4, 3, 4}, {9, 4, 9}},
                                  .samples = 64, .bounces = 0, .adaptive = true,
                                  .precomputeRadianceTransfer = relightable, .surfaceCache = false,
                                  .subdivisionLevels = 2};
            FProbeVolume field;
            String error;
            CHECK(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, cfg, field, error));
            CHECK(field.Valid() && !field.children.empty());
            // The 0.6 m slot is centered at X=0. Walk its length just below the slabs
            // at X=±0.5, Y=2.2, in child column 1 and child row 0 of each parent.
            for (uint32_t x : {3u, 4u})
            {
                uint32_t refined = 0;
                for (uint32_t z = 0; z < 8; ++z)
                {
                    uint32_t parent = field.cells[x + 8 * (2 + 3 * z)];
                    if (parent != ~0u)
                        for (uint32_t childZ = 0; childZ < 3; ++childZ)
                            refined += field.children[parent * 27 + 1 + 9 * childZ] != ~0u;
                }
                CHECK(refined >= 4);
            }
        }
    }

    // All eight octant centers are above the ceiling. The beam hides between the four lower probes.
    static void CheckBeamPlacement(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box)
    {
        auto t = gpu.BeginScene(2, 1, 1, false);
        t.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
        t.materials[0] = {.baseColorFactor = float4(1), .roughnessFactor = 1};
        t.instances[0] = {.transform = {.5f, .17f, .5f}, .scale = {12, .04f, 12}, .resourceIndex = box.index};
        t.instances[1] = {.transform = {.5f, -.05f, .5f}, .scale = {1.6f, .4f, .7f}, .resourceIndex = box.index};
        gpu.EndScene(t);

        ProbeBakeSettings cfg{.grid = {{-2, -1, -1}, {4, 2, 2}, {3, 2, 2}},
                              .samples = 64, .bounces = 0, .adaptive = true,
                              .precomputeRadianceTransfer = false, .surfaceCache = false, .subdivisionLevels = 2};
        FProbeVolume field;
        String error;
        auto bake = [&]
        {
            CHECK_MSG(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, cfg, field, error), "{}", error);
            CHECK(field.Valid());
        };
        bake();
        CHECK(field.children.size() == 54 && field.cells[0] != ~0u && field.cells[1] != ~0u);
        auto cell = [&](uint32_t x, uint32_t y, uint32_t z)
        {
            return 27 * field.cells[x / 3] + x % 3 + 3 * y + 9 * z;
        };
        auto& masks = field.cellVisibility[2 + cell(2, 1, 1)];
        CHECK(std::ranges::all_of(masks, [](uint8_t mask) { return mask == 0xcc; }));
        // All four junctions must get their full neighborhood, including diagonals.
        for (uint32_t z = 0; z < 3; ++z)
            for (uint32_t y = 0; y < 2; ++y)
                for (uint32_t x = 1; x <= 3; ++x)
                    CHECK(field.children[cell(x, y, z)] != ~0u);
        auto& left = field.bricks[field.children[cell(2, 1, 1)]];
        auto& right = field.bricks[field.children[cell(3, 1, 1)]];
        for (uint32_t i = 0; i < 16; ++i)
            CHECK(left.index[4 * i + 3] == right.index[4 * i]);

        // At the outer X/Y edge the smallest neighborhood is two cells along Z.
        cfg.grid = {{0, 0, -1}, {2, 1, 2}, {3, 2, 4}};
        cfg.subdivisionLevels = 1;
        bake();
        CHECK(field.cells[0] != ~0u && field.cells[2] != ~0u);
    }

    // A narrow column repeats through four cells. Adding an unrelated box
    // with mandatory 9x detail must not steal any of its local subdivision.
    static void CheckColumnPlacement(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box, float width)
    {
        auto scene = gpu.BeginScene(1, 1, 1, false);
        scene.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
        scene.instances[0] = {.transform = {.5f, 2, .5f}, .scale = {width, 6, width}, .resourceIndex = box.index};
        scene.materials[0] = {.baseColorFactor = float4(1)};
        gpu.EndScene(scene);

        ProbePlacement boxes[]{{{{0, 0, 0}, {1, 4, 1}}, 0, 2}, {{{4, 0, 0}, {5, 4, 1}}, 2, 2}};
        ProbeBakeSettings cfg{.grid = {{0, 0, 0}, {5, 4, 1}, {6, 5, 2}},
                              .samples = 64, .bounces = 0, .adaptive = true, .precomputeRadianceTransfer = false,
                              .surfaceCache = false, .subdivisionLevels = 2};
        String error;
        uint32_t original[4]{};
        for (uint32_t count : {1u, 2u})
        {
            cfg.regions = {boxes, count};
            FProbeVolume field;
            CHECK_MSG(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, cfg, field, error), "{}", error);
            CHECK(field.Valid() && !field.children.empty());
            for (uint32_t y = 0; y < 4; ++y)
            {
                auto parent = field.cells[field.BaseCellAt({0, y, 0})];
                CHECK(parent != ~0u);
                uint32_t mask = 0;
                for (uint32_t i = 0; i < 27; ++i)
                    if (field.children[27 * parent + i] != ~0u) mask |= 1u << i;
                for (uint32_t row = 0; row < 3; ++row)
                    CHECK_MSG(mask & (1u << (10 + 3 * row)), "Missing column subdivision at {} / {}, mask {}", y, row, mask);
                if (count == 1) original[y] = mask;
                else CHECK(original[y] == mask);
            }
        }
    }

    // Isolate fixed directional, point and emissive bounce in R, G and B.
    // Subtract primary emission so direct visibility cannot hide a broken reverse MIS weight.
    static void CheckLightSelection(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box)
    {
        auto t = gpu.BeginScene(2, 2, 12, false);
        t.instances[0] = {.transform = {0, -.1f, 0}, .scale = {8, .2f, 8}, .resourceIndex = box.index};
        t.instances[1] = {
            .transform = {1, 1.6f, 0}, .scale = {1.4f, .1f, 1.4f}, .materialIndex = 1, .resourceIndex = box.index};
        t.materials[0] = {.baseColorFactor = {.8f, .8f, .8f, 1}, .roughnessFactor = 1};
        t.materials[1] = {.baseColorFactor = {0, 0, 0, 1}, .emissiveFactor = {0, 0, 6}, .roughnessFactor = 1};
        t.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
        t.lights[1] = {.flags = kGSLightTypeDirectional, .color = {1, 0, 0}, .power = 2, .direction = {0, -1, 0}};
        for (int i = 0; i < 10; ++i)
            t.lights[i + 2] = {.flags = kGSLightTypePoint,
                               .color = {0, 1, 0},
                               .power = i ? .05f : 2.f,
                               .position = {-1.f + .25f * i, 1, .25f}};
        auto tables = gpu.EndScene(t);
        CHECK(tables.emissiveClusters.count && tables.lightBVH.valid && tables.lightBVH.distantNodes.count);
        ProbeBakeSettings cfg{.grid = {{-.2f, .4f, -.2f}, {.2f, .6f, .2f}, {2, 2, 2}},
                              .samples = 16384,
                              .guide = ProbeGuide::Uniform,
                              .bounces = 0,
                              .surfaceCache = false};
        String error;
        auto measure = [&]()
        {
            FProbeVolume v;
            CHECK(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, cfg, v, error));
            CHECK(bool(v.bakeOptions & FProbeVolume::LightBVH) == (cfg.lightSamplerMode == LightSampler::BVH));
            float3 sum(0);
            for (auto& probe : v.probes)
                for (int channel = 0; channel < 3; ++channel)
                    sum[channel] += unpackHalf1x16(probe.rgb[channel]);
            return sum / float(v.probes.size());
        };
        float3 primary = measure();
        cfg.bounces = 1;
        float3 bvh = measure() - primary;
        cfg.lightSamplerMode = LightSampler::Uniform;
        float3 uniform = measure() - primary;
        for (int channel = 0; channel < 3; ++channel)
        {
            std::fprintf(stderr, "Probe bounce channel %d: BVH %.5f, uniform %.5f\n", channel, bvh[channel],
                         uniform[channel]);
            CHECK(bvh[channel] > .01f && std::abs(bvh[channel] - uniform[channel]) < .07f * bvh[channel]);
        }
    }

    static void CheckBakeViewLights(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box)
    {
        // Lightwell's hand light still needs a sphere BLAS at zero power. Exercise
        // every procedural light shape in the same filtered view used by the Editor.
        auto t = gpu.BeginScene(1, 1, 5);
        t.instances[0] = {.transform = {0, -.1f, 0}, .scale = {4, .2f, 4}, .resourceIndex = box.index};
        t.materials[0] = {.baseColorFactor = {1, 1, 1, 1}, .roughnessFactor = 1};
        t.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
        t.lights[1] = {.flags = kGSLightTypeSpot, .color = {1, 1, 1}, .power = 0, .position = {0, 2, 0},
                       .direction = {0, -1, 0}, .params = {.025f, .96f, .87f, 0}};
        t.lights[2] = {.flags = kGSLightTypePoint, .color = {1, 0, 0}, .power = 8, .position = {0, 1, 0},
                       .params = {.05f, 0, 0, 0}};
        t.lights[3] = {.flags = kGSLightTypeDisk, .color = {0, 1, 0}, .power = 1, .position = {1, 1, 0},
                       .direction = {0, -1, 0}, .params = {.2f, .2f, 0, 0}, .dpdu = {1, 0, 0}, .dpdv = {0, 0, 1}};
        t.lights[4] = {.flags = kGSLightTypeRect, .color = {0, 0, 1}, .power = 1, .position = {-1, 1, 0},
                       .direction = {0, -1, 0}, .dpdu = {.2f, 0, 0}, .dpdv = {0, 0, .2f}};
        gpu.EndScene(t);

        const uint32_t mask[] = {1};
        GPUScene view(gpu, mask, t.lights, kDefaultGPUSceneUpdateFlags);
        FLightmapSurface surface{.position = {0, .01f, 0}, .geometric = {0, 1, 0}, .normal = {0, 1, 0}};
        auto bake = [&](GPUScene& scene)
        {
            FLightmap map;
            map.size = 1;
            map.samples = 256;
            map.bindings.push_back({});
            String error;
            CHECK_MSG(BakeLightmap(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), scene, {&surface, 1}, map, error),
                      "{}", error);
            CHECK(map.texels.size() == 1 && map.texels[0].Unpack().dc.x > 0);
            return map.texels[0];
        };
        auto expected = bake(gpu);
        auto actual = bake(view);
        CHECK(std::memcmp(&expected, &actual, sizeof(expected)) == 0);
    }

    static void CheckMappedTextureUpload(GPUScene& gpu)
    {
        UniquePtr<char, decltype(&SDL_free)> folder(SDL_GetPrefPath("", "Foundation Examples"), &SDL_free);
        CHECK(folder);
        char uuid[40];
        auto path = Format("{}{}.pixels", folder.get(), FUUID::Generate().Format(uuid, sizeof(uuid)));
        auto next = path + ".tmp";
        // Tightly packed R16F levels. The second mip starts at byte 70 in the file
        // and needs two bytes of staging padding on a transfer-only queue.
        Array<uint8_t, (7 * 5 + 3 * 2) * sizeof(uint16_t)> pixels{};
        pixels.fill(37);
        CHECK(SDL_SaveFile(path.c_str(), pixels.data(), pixels.size()));
        TextureHandle handle;
        {
            FTexture image(GLOBAL_ALLOC);
            image.Initialize(RHIResourceFormat::R16SignedFloat, RHITextureDimension::E2D, 7, 5, 1, 2);
            image.bytes.Borrow(AssetBytes::Open(path));
            auto descriptor = SerializedFromTexture(image);
            auto reader = image.BlobReader();
            CHECK(gpu.Upload(&reader, descriptor, handle) == GPUScene::Result::InProgress);
        }
        // Only the queued upload owns the old generation when the filename is replaced.
        pixels.fill(203);
        CHECK(SDL_SaveFile(next.c_str(), pixels.data(), pixels.size()));
        CHECK(!Platform::ReplaceFileGeneration(next, path));
        CHECK(SDL_RemovePath(path.c_str()));
        gpu.Join();
        CHECK(gpu.Query(handle) == GPUScene::Result::Ready);
    }

    static void CheckMaterialStreaming(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle box)
    {
        FTexture source(GLOBAL_ALLOC);
        source.Initialize(RHIResourceFormat::R8G8B8A8Unorm, RHITextureDimension::E2D, 513, 515, 1, 10);
        Vector<uint8_t> bytes(source.GetSize(), GLOBAL_ALLOC);
        size_t offset = 0;
        for (uint32_t mip = 0; mip < source.GetNumMips(); ++mip)
        {
            size_t end = offset + source.GetSubresourceSize(0, mip);
            for (; offset < end; offset += 4)
            {
                bytes[offset] = uint8_t(16 + mip * 20);
                bytes[offset + 3] = mip == 5 ? 0 : 255;
            }
        }
        // Only the transformed face centre lands on the green patch at (0.25, 0.75).
        GSUVTransform rotated{.offset = {.5f, .25f}, .scale = {1, .5f}, .rotation = radians(90.f)};
        for (uint32_t y = 320; y < 448; ++y)
            for (uint32_t x = 64; x < 192; ++x)
                bytes[4 * (y * source.GetWidth() + x) + 1] = 255;
        source.bytes.Borrow(AssetBytes::FromOwned(std::move(bytes)));
        auto descriptor = SerializedFromTexture(source);
        auto blobs = source.BlobReader();
        TextureHandle streamed, ordinary;
        CHECK(gpu.UploadMaterialTexture(blobs, descriptor, streamed) == GPUScene::Result::InProgress);
        CHECK(gpu.Upload(&blobs, descriptor, ordinary) == GPUScene::Result::InProgress);
        gpu.Join();
        auto commit = [&](TextureHandle handle, GSUVTransform uv = {})
        {
            auto t = gpu.BeginScene(1, 1, 1, false);
            t.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
            t.instances[0] = {.resourceIndex = box.index};
            t.materials[0] = {.baseColorTexture = handle.index, .baseColorFactor = {1, 1, 1, 1},
                              .roughnessFactor = 1, .baseColorUV = uv};
            gpu.EndScene(t);
        };
        commit(streamed);
        auto* r = ctx.renderer.get();
        RendererConfig cfg{.viewFlags = ViewFlagsBits::BaseColor, .renderExtent = {512, 512}};
        cfg.forceTextureLOD0 = true;
        RendererUBO ubo{};
        RendererOutputs out;
        FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1)};
        r->BeginSetup();
        auto resources = CreateGPUSceneRendererResources(r, &gpu);
        BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
        auto readback = Examples_ReadbackRGBA8(r, out.baseColorRoughness, cfg.renderExtent);
        r->EndSetup();
        gpu.textureStreaming.budgetMiB = 4;
        gpu.textureStreaming.uploadMiB = 1;
        size_t peak = 0, maxUpload = 0;
        Vector<Renderer::DebugGraphNode> nodes(GLOBAL_ALLOC);
        Vector<Renderer::DebugGraphEdge> edges(GLOBAL_ALLOC);
        r->DbgGetGraph(nodes, edges);
        Vector<double>* profile = nullptr;
        auto draw = [&](int channel = 0)
        {
            gpu.BeginTextureFrame();
            gpu.UpdateUBO(ubo);
            Examples_UpdateCameraUBO(ubo, r, camera, cfg);
            r->BeginExecute();
            if (profile)
            {
                float ns = 0;
                auto stamps = r->DbgProfilePassTiming(r->GetSync(), ns);
                uint64_t first = UINT64_MAX, last = 0;
                for (auto const& node : nodes)
                    if (node.used && 2 * size_t(node.handle) + 1 < stamps.size())
                    {
                        auto begin = stamps[2 * node.handle], end = stamps[2 * node.handle + 1];
                        if (end > begin && begin) { first = std::min(first, begin); last = std::max(last, end); }
                    }
                if (last > first) profile->push_back(double(last - first) * ns * 1e-6);
            }
            r->ExecuteFrame();
            r->EndExecute();
            r->WaitForFrame();
            auto stats = gpu.GetTextureStreamingStats();
            maxUpload = std::max(maxUpload, stats.uploaded);
            peak = std::max(peak, stats.resident + stats.pending + stats.retiring);
            CHECK(stats.uploaded <= (1u << 20));
            size_t center = (cfg.renderExtent.y / 2) * cfg.renderExtent.x + cfg.renderExtent.x / 2;
            return int(r->DerefResource(readback).Get<RHIBuffer*>()->Map<uint8_t>()[4 * center + channel]);
        };
        auto settle = [&](int expected)
        {
            for (uint32_t frame = 0; frame < 96; ++frame)
                if (draw() == expected) return;
            CHECK_MSG(false, "Streamed source mip did not resolve to red {}", expected);
        };
        CHECK(draw() == 76); // source mip 3 is the pinned 64x64 tail
        settle(16);
        CHECK(gpu.GetTextureStreamingStats().primaryReports > 0);
        auto full = gpu.GetTextureStreamingStats().resident;
        camera.center.x = 10;
        for (int i = 0; i < 32; ++i) draw();
        CHECK(gpu.GetTextureStreamingStats().resident < full);
        camera.center.x = 0;
        gpu.textureStreaming.budgetMiB = 1;
        settle(36); // mip zero cannot fit the budget
        String fixedError;
        CHECK(!gpu.BeginTextureFrame(true, &fixedError) && !fixedError.empty());
        CHECK(!gpu.GetTextureStreamingStats().waitingForFixedMip);
        gpu.textureStreaming.fixedMip = 1;
        for (int i = 0; i < 32 && !gpu.BeginTextureFrame(true, &fixedError); ++i) ctx.device->WaitIdle();
        CHECK(gpu.FixedTextureMipReady() && fixedError.empty());
        gpu.textureStreaming.fixedMip = 0;
        gpu.textureStreaming.budgetMiB = 4;
        settle(16);
        CHECK(peak <= (4u << 20));
        for (bool enabled : {false, true})
        {
            gpu.textureStreaming.feedback = enabled;
            for (int i = 0; i < 8; ++i) draw();
            Vector<double> times(GLOBAL_ALLOC);
            profile = &times;
            for (int i = 0; i < 40; ++i) draw();
            profile = nullptr;
            if (!times.empty())
            {
                std::sort(times.begin(), times.end());
                std::fprintf(stderr, "Material streaming 512x512 GPU frame median feedback %s %.4f ms (%zu frames)\n",
                             enabled ? "on" : "off", times[times.size() / 2], times.size());
            }
        }
        gpu.textureStreaming.fixed = true;
        gpu.textureStreaming.fixedMip = 4;
        settle(96);
        gpu.textureStreaming.fixedMip = 5;
        settle(0); // The alpha-tested surface disappears when the resident source mip is transparent.
        gpu.textureStreaming.fixedMip = 0;
        settle(16);
        CHECK(gpu.FixedTextureMipReady());
        gpu.textureStreaming.budgetMiB = 1;
        CHECK(!gpu.BeginTextureFrame(true, &fixedError) && !fixedError.empty());
        CHECK(!gpu.FixedTextureMipReady() && !gpu.GetTextureStreamingStats().waitingForFixedMip);
        gpu.textureStreaming.budgetMiB = 4;
        settle(16);
        int reference = draw();
        commit(ordinary);
        CHECK(draw() == reference && draw(1) == 0);
        commit(ordinary, rotated);
        CHECK(draw(1) == 255);
        std::fprintf(stderr, "Material streaming peak %zu bytes, maximum upload %zu bytes/frame\n", peak, maxUpload);
        Examples_ResetRenderer(ctx);
        // Inspect the raw overlay colors. A fixed coarse chain and a level-zero request have
        // distinct requested and resident colors. Missing detail returns to black after promotion.
        commit(streamed);
        cfg.viewFlags = ViewFlagsBits::TextureLOD;
        cfg.renderExtent = {64, 64};
        r = ctx.renderer.get();
        r->BeginSetup();
        auto debugScene = CreateGPUSceneRendererResources(r, &gpu);
        RendererOutputs debug;
        BuildRasterRenderGraph(r, &ubo, debugScene, cfg, debug, {});
        auto overlay = Examples_ReadbackRGBA8(r, debug.baseColorRoughness, cfg.renderExtent);
        r->EndSetup();
        auto mipColor = [&](uint32_t mode, uint32_t mip)
        {
            gpu.textureStreaming.fixedMip = mip;
            for (int i = 0; i < 32 && !gpu.BeginTextureFrame(true); ++i) ctx.device->WaitIdle();
            CHECK(gpu.FixedTextureMipReady());
            gpu.UpdateUBO(ubo);
            ubo.textureMipDebug = mode;
            Examples_UpdateCameraUBO(ubo, r, camera, cfg);
            Examples_NewFrame(r);
            r->WaitForFrame();
            auto pixel = r->DerefResource(overlay).Get<RHIBuffer*>()->Map<uint8_t>() + 4 * (32 * 64 + 32);
            return Array<int, 3>{pixel[0], pixel[1], pixel[2]};
        };
        CHECK(mipColor(0, 3)[2] >= 127);
        CHECK(mipColor(1, 3)[1] == 255);
        CHECK(mipColor(2, 3)[0] == 255);
        CHECK((mipColor(2, 0) == Array<int, 3>{0, 0, 0}));
        Examples_ResetRenderer(ctx);
        cfg.viewFlags = ViewFlagsBits::BaseColor;
        cfg.forceTextureLOD0 = false;
        // The front face spans 32 pixels, so a 513x515 texture should select mip 4.
        // Scaling both UV axes by 1/4 must shrink the reconstructed footprint to mip 2.
        {
            auto saved = camera;
            camera.radius = 2.5f;
            camera.fovY = 2 * std::atan(.5f);
            commit(ordinary);
            r = ctx.renderer.get();
            r->BeginSetup();
            auto scene = CreateGPUSceneRendererResources(r, &gpu);
            auto raster = cfg;
            raster.textureAnisoEnable = false;
            BuildRasterRenderGraph(r, &ubo, scene, raster, out, {});
            readback = Examples_ReadbackRGBA8(r, out.baseColorRoughness, cfg.renderExtent);
            r->EndSetup();
            int unscaled = draw();
            commit(ordinary, {.scale = {.25f, .25f}});
            int scaled = draw();
            CHECK_MSG(std::abs(unscaled - 96) <= 2 && std::abs(scaled - 56) <= 2,
                      "Visibility resolve expected mip 4 and 2, got red {} and {}", unscaled, scaled);
            camera = saved;
            Examples_ResetRenderer(ctx);
        }
        // Compare the same image, sampler and camera through both path-tracing material paths.
        cfg.renderExtent = {64, 64};
        cfg.ptSharc = false;
        for (auto kind : {ExampleRenderer::RealtimePT, ExampleRenderer::ProgressivePT})
        {
            r = ctx.renderer.get();
            commit(streamed);
            RendererOutputs trace;
            r->BeginSetup();
            auto scene = CreateGPUSceneRendererResources(r, &gpu);
            Example_BuildExampleRenderer(kind, r, &ubo, scene, cfg, trace);
            auto image = Examples_BuildTonemappingPass(r, &ubo, trace, false);
            auto result = Examples_ReadbackRGBA8(r, image, cfg.renderExtent);
            r->EndSetup();
            auto sample = [&](int channel = 0)
            {
                ubo.ptMaterialMip = gpu.textureStreaming.PathTracingMip();
                gpu.BeginTextureFrame(ubo.ptMaterialMip >= 0);
                gpu.UpdateUBO(ubo);
                Examples_UpdateCameraUBO(ubo, r, camera, cfg);
                ubo.accumulatedFrames = 0;
                Examples_NewFrame(r);
                r->WaitForFrame();
                return r->DerefResource(result).Get<RHIBuffer*>()->Map<uint8_t>()[4 * (32 * 64 + 32) + channel];
            };
            auto fullMip = sample();
            commit(ordinary);
            CHECK(fullMip == sample() && fullMip != 0);
            commit(ordinary, rotated);
            CHECK(sample(1) > 127);
            gpu.textureStreaming.fixed = false;
            commit(ordinary, {.scale = {0, 0}});
            CHECK(sample() == fullMip);
            commit(ordinary, {.scale = {128, 128}});
            CHECK(sample() > fullMip);
            gpu.textureStreaming.fixed = true;
            commit(streamed);
            gpu.textureStreaming.fixedMip = 4;
            for (int i = 0; i < 32 && !gpu.FixedTextureMipReady(); ++i) sample();
            const auto coarseMip = sample();
            CHECK(gpu.FixedTextureMipReady() && coarseMip > fullMip);
            commit(ordinary);
            CHECK(sample() == coarseMip); // Same source mip on an image whose physical base is still zero.
            gpu.textureStreaming.fixedMip = 5;
            CHECK(sample() == 0); // The ordinary image's mip 5 also controls alpha-tested visibility.
            commit(streamed);
            gpu.textureStreaming.fixedMip = 0;
            for (int i = 0; i < 32 && !gpu.FixedTextureMipReady(); ++i) sample();
            CHECK(gpu.FixedTextureMipReady());

            // Release the fixed chain. Both tracers must request detail with only the tail
            // resident, even when full-resolution fixed rendering would exceed the budget.
            gpu.textureStreaming.fixedMip = 3;
            for (int i = 0; i < 32 && !gpu.FixedTextureMipReady(); ++i) sample();
            CHECK(gpu.FixedTextureMipReady());
            gpu.textureStreaming.fixed = false;
            gpu.textureStreaming.fixedMip = 0;
            gpu.textureStreaming.budgetMiB = 1;
            CHECK(!gpu.FixedTextureBudgetError().empty());
            const auto tail = gpu.GetTextureStreamingStats();
            for (int i = 0; i < 64 && gpu.GetTextureStreamingStats().tailsOnly; ++i) sample();
            CHECK(ubo.ptMaterialMip == -1 && ubo.textureFeedback);
            const auto detail = gpu.GetTextureStreamingStats();
            CHECK(detail.primaryReports > tail.primaryReports && detail.resident > tail.resident);
            CHECK(!detail.waitingForFixedMip && detail.resident <= (1u << 20));
            gpu.textureStreaming.budgetMiB = 4;
            gpu.textureStreaming.fixed = true;
            for (int i = 0; i < 32 && !gpu.FixedTextureMipReady(); ++i) sample();
            CHECK(gpu.FixedTextureMipReady());
            Examples_ResetRenderer(ctx);
        }

        // A constant emitter changes from red 76 (tail) to 16 (mip zero). Read the linear
        // running mean and per-pixel SPP through promotion, past the old adaptive cutoff.
        {
            auto t = gpu.BeginScene(1, 1, 1, false);
            t.instances[0] = {.resourceIndex = box.index};
            t.materials[0] = {.emissiveTexture = streamed.index, .baseColorFactor = float4(1),
                              .emissiveFactor = float3(1), .roughnessFactor = 1};
            t.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
            gpu.EndScene(t);
            gpu.textureStreaming.fixed = false;
            gpu.textureStreaming.streamPT = false;
            gpu.textureStreaming.fixedMip = 3;
            CHECK(gpu.textureStreaming.PathTracingMip() == 3);
            for (int i = 0; i < 32 && !gpu.BeginTextureFrame(true); ++i) ctx.device->WaitIdle();
            CHECK(gpu.FixedTextureMipReady());
            gpu.textureStreaming.streamPT = true;
            ubo.ptMaterialMip = gpu.textureStreaming.PathTracingMip();
            ubo.ptSamplesPerPixel = 3;
            cfg.viewFlags = {};
            cfg.forceTextureLOD0 = true;
            r = ctx.renderer.get();
            r->BeginSetup();
            auto scene = CreateGPUSceneRendererResources(r, &gpu);
            RendererOutputs trace;
            Example_BuildExampleRenderer(ExampleRenderer::ProgressivePT, r, &ubo, scene, cfg, trace);
            auto pixels = Examples_ReadbackColor(r, trace.diffuse, cfg.renderExtent, sizeof(float4));
            r->EndSetup();
            uint32_t coarseSamples = 0;
            for (int i = 0; i < 24; ++i)
            {
                CHECK(gpu.BeginTextureFrame());
                gpu.UpdateUBO(ubo);
                Examples_UpdateCameraUBO(ubo, r, camera, cfg);
                Examples_NewFrame(r);
                r->WaitForFrame();
                if (gpu.GetTextureStreamingStats().tailsOnly) coarseSamples += ubo.ptSamplesPerPixel;
                ubo.accumulatedFrames += ubo.ptSamplesPerPixel;
                auto* color = r->DerefResource(pixels).Get<RHIBuffer*>()->Map<float4>();
                const float expected = (16.f + 60.f * coarseSamples / ubo.accumulatedFrames) / 255.f;
                CHECK_MSG(std::abs(color[32 * 64 + 32].x - expected) < .001f,
                          "Streaming mean {} expected {} at {} spp", color[32 * 64 + 32].x, expected, ubo.accumulatedFrames);
                for (int j = 0; j < 64 * 64; ++j)
                    CHECK(color[j].w == float(ubo.accumulatedFrames));
            }
            CHECK(coarseSamples && coarseSamples < ubo.accumulatedFrames);
            ubo.ptSamplesPerPixel = 1;
            Examples_ResetRenderer(ctx);
        }

        // The only textured surface is a wall behind the camera. A mirror on the cube sends
        // rays back to the wall, which must acquire detail through secondary feedback alone.
        ubo.ptMaterialMip = -1;
        cfg.forceTextureLOD0 = true;
        auto mirror = gpu.BeginScene(2, 2, 1, false);
        mirror.instances[0] = {.resourceIndex = box.index};
        mirror.instances[1] = {.transform = {0, 0, 4}, .scale = {16, 16, .25f}, .materialIndex = 1, .resourceIndex = box.index};
        mirror.materials[0] = {.baseColorFactor = float4(1), .metallicFactor = 1, .roughnessFactor = .005f,
                               .ior = 1.5f, .specularFactor = 1, .specularColorFactor = float3(1)};
        mirror.materials[1] = {.baseColorTexture = streamed.index, .baseColorFactor = float4(1), .roughnessFactor = .5f};
        mirror.lights[0] = {.flags = kGSLightTypeEnvironment, .color = float3(1), .power = 1};
        gpu.EndScene(mirror);
        gpu.textureStreaming.fixedMip = 3;
        for (int i = 0; i < 32 && !gpu.BeginTextureFrame(true); ++i) ctx.device->WaitIdle();
        CHECK(gpu.FixedTextureMipReady());
        auto coarse = gpu.GetTextureStreamingStats();
        gpu.textureStreaming.fixed = false;
        r = ctx.renderer.get();
        cfg.viewFlags = {};
        ubo.ptMaxBounces = 2;
        RendererOutputs reflected;
        r->BeginSetup();
        auto scene = CreateGPUSceneRendererResources(r, &gpu);
        Example_BuildExampleRealtimePathtracerRenderGraph(r, &ubo, scene, cfg, reflected);
        auto image = Examples_BuildTonemappingPass(r, &ubo, reflected, false);
        Examples_ReadbackRGBA8(r, image, cfg.renderExtent);
        r->EndSetup();
        for (int i = 0; i < 64; ++i)
        {
            gpu.BeginTextureFrame();
            gpu.UpdateUBO(ubo);
            Examples_UpdateCameraUBO(ubo, r, camera, cfg);
            Examples_NewFrame(r);
            r->WaitForFrame();
            if (gpu.GetTextureStreamingStats().resident > coarse.resident) break;
        }
        auto reflectedStats = gpu.GetTextureStreamingStats();
        CHECK(reflectedStats.primaryReports == coarse.primaryReports);
        CHECK(reflectedStats.secondaryReports >= coarse.secondaryReports + 2 && reflectedStats.resident > coarse.resident);
        Examples_ResetRenderer(ctx);
        gpu.textureStreaming = {};
        gpu.Retire(Vector<GeometryHandle>(GLOBAL_ALLOC), Vector<TextureHandle>({ordinary, streamed}, GLOBAL_ALLOC));
        ctx.device->WaitIdle();
        gpu.Join();
        CHECK(gpu.GetTextureStreamingStats().textures == 0);

        // The last reflection readback can still be queued on the CPU as the logical slot is reused.
        // A replacement with no sampled pixels must stay at the tail.
        FTexture compressed(GLOBAL_ALLOC);
        compressed.Initialize(RHIResourceFormat::Bc7Unorm, RHITextureDimension::E2D, 1025, 1027, 1, 11);
        FTexture color(GLOBAL_ALLOC);
        color.Initialize(RHIResourceFormat::R8G8B8A8Unorm, RHITextureDimension::E2D, 4, 4);
        color.bytes.resize(color.GetSize());
        Vector<uint8_t> blocks(compressed.GetSize(), GLOBAL_ALLOC);
        size_t blockOffset = 0;
        for (uint32_t level = 0; level < compressed.GetNumMips(); ++level)
        {
            for (size_t i = 0; i < color.bytes.size(); i += 4)
            {
                color.bytes[i] = level ? 0 : 255;
                color.bytes[i + 2] = level ? 255 : 0;
                color.bytes[i + 3] = 255;
            }
            auto encoded = color.EncodeBC7();
            size_t end = blockOffset + compressed.GetSubresourceSize(0, level);
            for (; blockOffset < end; blockOffset += 16)
                std::memcpy(blocks.data() + blockOffset, encoded.bytes.data(), 16);
        }
        compressed.bytes.Borrow(AssetBytes::FromOwned(std::move(blocks)));
        auto compressedDescriptor = SerializedFromTexture(compressed);
        auto compressedBlobs = compressed.BlobReader();
        TextureHandle replacement;
        CHECK(gpu.UploadMaterialTexture(compressedBlobs, compressedDescriptor, replacement) == GPUScene::Result::InProgress);
        CHECK(replacement.index == streamed.index && replacement.version != streamed.version);
        gpu.Join();
        auto baseline = gpu.GetTextureStreamingStats();
        for (int i = 0; i < 8; ++i)
        {
            gpu.BeginTextureFrame();
            ctx.device->WaitIdle();
        }
        auto idle = gpu.GetTextureStreamingStats();
        CHECK(idle.resident == baseline.resident && !idle.pending &&
              idle.primaryReports == baseline.primaryReports && idle.secondaryReports == baseline.secondaryReports);
        // An odd-sized BC7 mip exceeds one staging frame. Its final block row is partial in both axes.
        gpu.textureStreaming.uploadMiB = 1;
        commit(replacement);
        r = ctx.renderer.get();
        cfg.viewFlags = ViewFlagsBits::BaseColor;
        r->BeginSetup();
        auto bcScene = CreateGPUSceneRendererResources(r, &gpu);
        RendererOutputs bc;
        BuildRasterRenderGraph(r, &ubo, bcScene, cfg, bc, {});
        auto bcReadback = Examples_ReadbackRGBA8(r, bc.baseColorRoughness, cfg.renderExtent);
        r->EndSetup();
        for (uint32_t mip : {1u, 0u})
        {
            gpu.textureStreaming.fixedMip = mip;
            for (int i = 0; i < 32 && !gpu.BeginTextureFrame(true); ++i)
            {
                CHECK(gpu.GetTextureStreamingStats().uploaded <= (1u << 20));
                ctx.device->WaitIdle();
            }
            CHECK(gpu.FixedTextureMipReady());
            gpu.UpdateUBO(ubo);
            Examples_UpdateCameraUBO(ubo, r, camera, cfg);
            Examples_NewFrame(r);
            r->WaitForFrame();
            auto pixel = r->DerefResource(bcReadback).Get<RHIBuffer*>()->Map<uint8_t>() + 4 * (32 * 64 + 32);
            CHECK(pixel[mip == 0 ? 0 : 2] >= 254 && pixel[mip == 0 ? 2 : 0] <= 1);
        }
        Examples_ResetRenderer(ctx);
        gpu.Retire(Vector<GeometryHandle>(GLOBAL_ALLOC), Vector<TextureHandle>({replacement}, GLOBAL_ALLOC));
        ctx.device->WaitIdle();
        gpu.Join();
    }

    // Compare the compiler's vector clocks against explicit transitive closure. Every event
    // touches one unique buffer and one shared by several events on either queue.
    static void CheckFrameGraphLifetimes(ExampleVulkanContext& ctx)
    {
        constexpr unsigned count = 12, resources = count + 4;
        uint32_t seed = 0x1a507u;
        auto next = [&] { return seed = seed * 1664525u + 1013904223u; };
        for (unsigned trial = 0; trial < 12; ++trial)
        {
            Examples_ResetRenderer(ctx, {.asyncCompute = trial != 0, .threadCount = 0});
            auto* r = ctx.renderer.get();
            r->BeginSetup();
            ResourceHandle buffers[resources];
            for (auto& buffer : buffers)
                buffer = r->CreateResource("Lifetime",
                                           RHIBufferDesc{.usage = RHIBufferUsageBits::TransferSource, .size = 4});
            uint32_t uses[resources]{}, dependencies[count]{}, ancestors[count]{};
            RHIDeviceQueueType queues[count]{};
            PassHandle passes[count]{};
            for (unsigned i = 0; i < count; ++i)
            {
                queues[i] = r->IsAsyncComputeEnabled() && (next() & 0x80000000u) ? RHIDeviceQueueType::Compute
                                                                                 : RHIDeviceQueueType::Graphics;
                const unsigned shared = count + (next() >> 30);
                uses[i] = 1u << i;
                uses[shared] |= 1u << i;
                dependencies[i] = (next() >> 20) & ((1u << i) - 1);
                dependencies[i] &= next() >> 20;
                passes[i] = r->CreatePass(
                    "Lifetime event", queues[i], 0,
                    [=, &passes](PassHandle p, Renderer* g)
                    {
                        if (i)
                            g->OrderPassSubmission(p, passes[i - 1]);
                        for (unsigned j = 0; j < i; ++j)
                            if (dependencies[i] & (1u << j))
                                g->BindPass(p, passes[j]);
                        g->BindBufferCopySrc(p, buffers[i]);
                        g->BindBufferCopySrc(p, buffers[shared]);
                    },
                    [](PassHandle, Renderer*, RHICommandList*) {});
            }
            r->EndSetup();
            // A semaphore is signaled at group exit. Waiting for an early producer also
            // orders the other queue's later passes in that same submission.
            for (unsigned i = 0; i < count; ++i)
            {
                auto group = [&](unsigned j) { return r->GetTrackedPass(passes[j]).groupIndex; };
                for (unsigned j = 0; j < i; ++j)
                {
                    bool edge = queues[i] == queues[j];
                    for (unsigned k = 0; k < i; ++k)
                        edge |= (dependencies[i] & (1u << k)) && group(k) == group(j);
                    if (edge)
                        ancestors[i] |= (1u << j) | ancestors[j];
                }
            }
            const auto tracked = r->GetTrackedResources();
            for (unsigned a = 0; a < resources; ++a)
                for (unsigned b = 0; b < resources; ++b)
                {
                    bool ordered = uses[a] && uses[b];
                    for (unsigned i = 0; i < count; ++i)
                        if (uses[b] & (1u << i))
                            ordered &= (ancestors[i] & uses[a]) == uses[a];
                    CHECK_MSG(tracked[buffers[a]].lifetime.EndsBefore(tracked[buffers[b]].lifetime) == ordered,
                              "Trial {} expected EndsBefore({}, {}) = {}", trial, a, b, ordered);
                }
        }
    }

    static void CheckFrameGraphPriority(ExampleVulkanContext& ctx)
    {
        using enum RHIDeviceQueueType;
        Examples_ResetRenderer(ctx);
        auto* r = ctx.renderer.get();
        r->BeginSetup();
        const auto first = r->CreatePass("First", Compute, 0, FSetupDefault{}, FRecordDefault{});
        const auto high = r->CreatePass("High priority", Compute, 1, FSetupDefault{}, FRecordDefault{});
        const auto last = r->CreatePass("Last", Compute, 0, FSetupDefault{}, FRecordDefault{});
        const auto join = r->CreatePass(
            "Join", Compute, 2,
            [=](PassHandle p, Renderer* g)
            {
                for (auto input : {first, high, last})
                    g->BindPass(p, input);
            },
            FRecordDefault{});
        r->EndSetup();
        auto order = [&](PassHandle p) { return r->GetTrackedPass(p).ord; };
        CHECK(order(high) < order(first) && order(first) < order(last) && order(last) < order(join));
    }

    // Read back actual transfer results as well as checking the compiled wait edges.
    static void CheckFrameGraphSynchronization(ExampleVulkanContext& ctx)
    {
        using enum RHIDeviceQueueType;
        for (bool async : {false, true})
            for (uint32_t workers : {0u, 4u})
            {
                const bool profile = async || workers != 0;
                const bool split = workers != 0;
                Examples_ResetRenderer(ctx, {.asyncCompute = async, .threadCount = workers,
                                             .profilePasses = profile, .profilePassSetup = split});
                auto* r = ctx.renderer.get();
                r->BeginSetup();
                const RHIBufferDesc word{
                    .usage = RHIBufferUsageBits::TransferSource | RHIBufferUsageBits::TransferDestination, .size = 4};
                const auto x = r->CreateResource("Scratch", word);
                const auto image = r->CreateResource("Independent mips",
                                                     RHITextureDesc{.usage = RHITextureUsageBits::TransferSource |
                                                                        RHITextureUsageBits::TransferDestination,
                                                                    .extent = {2, 2, 1},
                                                                    .format = RHIResourceFormat::R8G8B8A8Unorm,
                                                                    .mipLevels = 2});
                const auto mip0 = RHITextureSubresourceRange::Create();
                const auto mip1 = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color, 1);
                const auto pixel =
                    r->CreateResource("Mip result",
                                      RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Readback,
                                                                 .hostAccess = RHIResourceHostAccess::ReadWrite,
                                                                 .coherent = true},
                                                    .usage = RHIBufferUsageBits::TransferDestination,
                                                    .size = 4});
                const auto history = r->CreateTemporalResource("History", word);
                const auto output =
                    r->CreateResource("Transfer results",
                                      RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Readback,
                                                                 .hostAccess = RHIResourceHostAccess::ReadWrite,
                                                                 .coherent = true},
                                                    .usage = RHIBufferUsageBits::TransferDestination,
                                                    .size = 16});
                const auto noop = [](PassHandle, Renderer*, RHICommandList*) {};
                // Leave a hole in the query pool before the first live timestamps.
                const auto unused = r->CreatePass("Culled", Graphics, 0, [](PassHandle, Renderer*) {}, noop);
                const auto first = r->CreatePass(
                    "Delayed producer", Compute, 0,
                    [=](PassHandle p, Renderer* g)
                    {
                        g->BindBufferCopyDst(p, x);
                        g->BindTextureCopyDst(p, image, mip1);
                    },
                    [=](PassHandle, Renderer* g, RHICommandList* cmd)
                    {
                        if (workers && g->GetFrame() == 1)
                            std::this_thread::sleep_for(std::chrono::milliseconds(2));
                        cmd->FillBuffer(g->DerefResource(x).Get<RHIBuffer*>(), 17);
                        cmd->ClearColorImage(g->DerefResource(image).Get<RHITexture*>(), RHITextureLayout::TransferDst,
                                             {0, 0, 1, 1}, mip1);
                    });
                const auto independent = r->CreatePass(
                    "Independent work", Graphics, 0,
                    [=](PassHandle p, Renderer* g)
                    {
                        g->OrderPassSubmission(p, first);
                        g->BindTextureCopyDst(p, image, mip0);
                    },
                    [=](PassHandle, Renderer* g, RHICommandList* cmd)
                    {
                        cmd->ClearColorImage(g->DerefResource(image).Get<RHITexture*>(), RHITextureLayout::TransferDst,
                                             {1, 0, 0, 1}, mip0);
                    });
                const auto explicitWait = r->CreatePass(
                    "Explicit wait", Graphics, 0,
                    [=](PassHandle p, Renderer* g)
                    {
                        g->OrderPassSubmission(p, independent);
                        g->BindPass(p, first);
                    },
                    noop);
                const auto second = r->CreatePass(
                    "History producer", Compute, 0,
                    [=](PassHandle p, Renderer* g)
                    {
                        g->OrderPassSubmission(p, explicitWait);
                        g->BindTextureCopySrc(p, image, mip0);
                        g->BindBufferCopyDst(p, pixel);
                        g->BindBufferCopyDst(p, history.Current());
                    },
                    [=](PassHandle, Renderer* g, RHICommandList* cmd)
                    {
                        cmd->CopyImageToBuffer(g->DerefResource(image).Get<RHITexture*>(),
                                               RHITextureLayout::TransferSrc, g->DerefResource(pixel).Get<RHIBuffer*>(),
                                               {{{.srcLayer = mip0.layer, .extent = {1, 1, 1}}}});
                        cmd->FillBuffer(g->DerefResource(history.Current()).Get<RHIBuffer*>(),
                                        100u + uint32_t(g->GetFrame()));
                    });
                const auto join = r->CreatePass(
                    "Join two producers", Graphics, 0,
                    [=](PassHandle p, Renderer* g)
                    {
                        g->BindBufferCopySrc(p, x);
                        g->BindBufferCopySrc(p, history.Current());
                        g->BindBufferCopySrc(p, history.Previous());
                        g->BindBufferCopyDst(p, output);
                    },
                    [=](PassHandle, Renderer* g, RHICommandList* cmd)
                    {
                        auto* dst = g->DerefResource(output).Get<RHIBuffer*>();
                        cmd->CopyBuffer(g->DerefResource(x).Get<RHIBuffer*>(), dst, {{{.size = 4}}});
                        cmd->CopyBuffer(g->DerefResource(history.Current()).Get<RHIBuffer*>(), dst,
                                        {{{.dstOffset = 4, .size = 4}}});
                        if (g->IsPreviousValid(history))
                            cmd->CopyBuffer(g->DerefResource(history.Previous()).Get<RHIBuffer*>(), dst,
                                            {{{.dstOffset = 8, .size = 4}}});
                    });
                const auto overwrite = r->CreatePass(
                    "Overwrite after reader", Compute, 0, [=](PassHandle p, Renderer* g)
                    { g->BindBufferCopyDst(p, x); }, [=](PassHandle, Renderer* g, RHICommandList* cmd)
                    { cmd->FillBuffer(g->DerefResource(x).Get<RHIBuffer*>(), 23); });
                const auto last = r->CreatePass(
                    "Final read", Graphics, 0,
                    [=](PassHandle p, Renderer* g)
                    {
                        g->BindBufferCopySrc(p, x);
                        g->BindBufferCopyDst(p, output);
                    },
                    [=](PassHandle, Renderer* g, RHICommandList* cmd)
                    {
                        cmd->CopyBuffer(g->DerefResource(x).Get<RHIBuffer*>(),
                                        g->DerefResource(output).Get<RHIBuffer*>(), {{{.dstOffset = 12, .size = 4}}});
                    });
                r->EndSetup();
                Vector<Renderer::DebugGraphNode> nodes(GLOBAL_ALLOC);
                Vector<Renderer::DebugGraphEdge> edges(GLOBAL_ALLOC);
                r->DbgGetGraph(nodes, edges);
                CHECK(!r->GetTrackedResources()[history.Current()].aliasesMemory);
                CHECK(!r->GetTrackedResources()[history.Previous()].aliasesMemory);
                CHECK(nodes[independent].waitOrdinal == 0);
                const auto& lifetime = r->GetTrackedResources()[image].lifetime;
                CHECK(!lifetime.before.ticks[0] && !lifetime.before.ticks[1]);
                if (r->IsAsyncComputeEnabled())
                {
                    CHECK(nodes[first].signalOrdinal == 1 && nodes[second].signalOrdinal == 2);
                    // The mip transition executes at the earlier producer, before the explicit wait.
                    CHECK(nodes[second].waitOrdinal == nodes[independent].signalOrdinal);
                    CHECK(nodes[second].waitOrdinal < nodes[explicitWait].signalOrdinal);
                    CHECK(nodes[explicitWait].waitOrdinal == nodes[first].signalOrdinal);
                    CHECK(nodes[join].waitOrdinal == nodes[second].signalOrdinal);
                    CHECK(nodes[overwrite].waitOrdinal == nodes[join].signalOrdinal);
                    CHECK(nodes[last].waitOrdinal == nodes[overwrite].signalOrdinal);
                }
                else
                    for (auto const& node : nodes)
                        CHECK(node.queue == Graphics && !node.waitOrdinal);

                for (uint32_t frame = 0; frame < 5; ++frame)
                {
                    if (frame == 2)
                        r->InvalidateTemporalResource(history);
                    CHECK(r->IsPreviousValid(history) == (frame != 0 && frame != 2));
                    Examples_NewFrame(r);
                    r->WaitForFrame();
                    float ns{};
                    Span<const uint64_t> starts;
                    const auto ticks = r->DbgProfilePassTiming(r->GetSync(), ns, &starts);
                    if (!profile || !r->GetDevice()->GetCapabilities().timestampQueries || !frame)
                    {
                        CHECK(ticks.empty() && starts.empty());
                    }
                    else
                    {
                        CHECK(ns > 0 && ticks.size() == 2 * nodes.size());
                        CHECK(starts.size() == (split ? nodes.size() : 0));
                        CHECK(!nodes[unused].used && !ticks[2 * unused] && !ticks[2 * unused + 1]);
                        if (split)
                            CHECK(!starts[unused]);
                        for (auto h : {first, independent, second, join, overwrite, last})
                        {
                            CHECK(ticks[2 * h] && ticks[2 * h] <= ticks[2 * h + 1]);
                            if (split)
                                CHECK(ticks[2 * h] <= starts[h] && starts[h] <= ticks[2 * h + 1]);
                        }
                    }
                    auto* values = r->DerefResource(output).Get<RHIBuffer*>()->Map<uint32_t>();
                    CHECK(values[0] == 17 && values[1] == 100 + frame && values[3] == 23);
                    auto* rgba = r->DerefResource(pixel).Get<RHIBuffer*>()->Map<uint8_t>();
                    CHECK(rgba[0] == 255 && rgba[1] == 0 && rgba[2] == 0 && rgba[3] == 255);
                    if (frame != 0 && frame != 2)
                        CHECK(values[2] == 99 + frame);
                }
            }
        Examples_ResetRenderer(ctx);
        std::fprintf(stderr, "Frame graph synchronization checks passed\n");
    }

    static void CheckAllocationUserData(RHIDevice* device)
    {
        // Equal contents, distinct identities. The query excludes the second tag but its bytes count in the total.
        int tags[2]{};
        RHIAllocationGroup groups[] = {{&tags[0]}, {nullptr}};
        const size_t baseline = device->QueryMemoryDistribution(groups);
        const size_t untagged = groups[1].bytes;
        CHECK(groups[0].bytes == 0);
        auto buffer = device->CreateBuffer({.resource = {.userData = &tags[1]},
                                            .usage = RHIBufferUsageBits::TransferSource, .size = 256});
        RHITextureDesc desc{.resource = {.userData = &tags[0]},
                            .usage = RHITextureUsageBits::SampledImage,
                            .extent = {16, 16, 1},
                            .format = RHIResourceFormat::R8G8B8A8Unorm};
        size_t requiredBytes{};
        CHECK(!device->TryCreateTexture(desc, 0, requiredBytes));
        CHECK(device->QueryMemoryDistribution(groups) == baseline + buffer->GetAllocationSize());
        CHECK(groups[0].bytes == 0 && groups[1].bytes == untagged);

        auto texture = device->CreateTexture(desc);
        const size_t textureBytes = texture->GetAllocationSize();
        auto view = texture->CreateTextureView({.format = desc.format, .range = RHITextureSubresourceRange::Create()});
        auto retained = view->RetainForSampling();
        view.Reset();
        texture.Reset();
        buffer.Reset();
        CHECK(device->QueryMemoryDistribution(groups) == baseline + textureBytes);
        CHECK(groups[0].bytes == textureBytes && groups[1].bytes == untagged);
        retained.reset();
        CHECK(device->QueryMemoryDistribution(groups) == baseline);
        CHECK(groups[0].bytes == 0);
    }

    // G writes one 64 MiB buffer, C needs both halves simultaneously, then G reuses the full range.
    static void CheckTransientMemory(ExampleVulkanContext& ctx)
    {
        using enum RHIDeviceQueueType;
        using enum TransientMemoryMode;
        constexpr size_t half = 32u << 20;
        for (auto mode : {Independent, ZeroOffset, Offset, Auto})
        {
            Examples_ResetRenderer(ctx, {.transientMemory = mode, .headlessFramesInFlight = 2});
            auto* r = ctx.renderer.get();
            r->BeginSetup();
            const RHIBufferDesc whole{.usage =
                                          RHIBufferUsageBits::TransferSource | RHIBufferUsageBits::TransferDestination,
                                      .size = 2 * half};
            auto part = whole;
            part.size = half;
            const auto first = r->CreateResource("Whole", whole);
            const auto left = r->CreateResource("Left", part);
            const auto right = r->CreateResource("Right", part);
            const auto joined = r->CreateResource("Joined", whole);
            const auto output =
                r->CreateResource("Readback",
                                  RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Readback,
                                                             .hostAccess = RHIResourceHostAccess::ReadWrite,
                                                             .coherent = true},
                                                .usage = RHIBufferUsageBits::TransferDestination,
                                                .size = 3 * 16});
            auto roundTrip = [&](RHIDeviceQueueType queue, PassHandle after, auto buffers, size_t index)
            {
                r->CreatePass(
                    "Fill", queue, 0,
                    [=](PassHandle p, Renderer* g)
                    {
                        if (after != kInvalidHandle)
                            g->BindPass(p, after);
                        for (auto h : buffers)
                            g->BindBufferCopyDst(p, h);
                    },
                    [=](PassHandle, Renderer* g, RHICommandList* cmd)
                    {
                        uint32_t value = uint32_t(10 * g->GetFrame() + index + 1);
                        for (auto h : buffers)
                            cmd->FillBuffer(g->DerefResource(h).template Get<RHIBuffer*>(), value++);
                    });
                return r->CreatePass(
                    "Read back", queue, 0,
                    [=](PassHandle p, Renderer* g)
                    {
                        for (auto h : buffers)
                            g->BindBufferCopySrc(p, h);
                        g->BindBufferCopyDst(p, output);
                    },
                    [=](PassHandle, Renderer* g, RHICommandList* cmd)
                    {
                        auto* dst = g->DerefResource(output).Get<RHIBuffer*>();
                        size_t offset = 16 * g->GetFrame() + 4 * index;
                        for (auto h : buffers)
                        {
                            auto* src = g->DerefResource(h).template Get<RHIBuffer*>();
                            cmd->CopyBuffer(src, dst,
                                            {{{.srcOffset = src->mDesc.size - 4, .dstOffset = offset, .size = 4}}});
                            offset += 4;
                        }
                    });
            };
            auto split = roundTrip(Graphics, kInvalidHandle, Array<ResourceHandle, 1>{first}, 0);
            auto join = roundTrip(Compute, split, Array<ResourceHandle, 2>{left, right}, 1);
            roundTrip(Graphics, join, Array<ResourceHandle, 1>{joined}, 3);
            r->EndSetup();

            auto const& stats = r->GetTransientMemoryStats();
            const auto tracked = r->GetTrackedResources();
            CHECK(!tracked[output].aliasesMemory && tracked[output].placement.owner == output);
            Vector<Renderer::MemoryStat> allocations(GLOBAL_ALLOC);
            r->DbgGetMemoryStatistics(allocations);
            uint64_t allocated = 0;
            for (auto const& allocation : allocations)
                allocated += allocation.bytes;
            CHECK(allocated == stats.allocatedBytes);
            for (auto const& resource : tracked)
            {
                auto const& range = resource.placement;
                CHECK(range.owner < tracked.size() && range.bytes);
                auto const& backing = tracked[range.owner].placement;
                CHECK(backing.owner == range.owner && !backing.offset && range.offset + range.bytes <= backing.bytes);
                if (mode == Independent)
                    CHECK(range.owner == resource.handle);
            }
            const auto large = ctx.device->GetMemoryRequirements(whole);
            const auto small = ctx.device->GetMemoryRequirements(part);
            if (!large.dedicated && !small.dedicated && large.alignment && small.alignment &&
                small.size == half && large.size == 2 * half &&
                large.alignment % small.alignment == 0 && half % small.alignment == 0 &&
                !(large.memoryTypeBits & ~small.memoryTypeBits))
            {
                CHECK(stats.zeroOffsetBytes + 3 * half == stats.logicalBytes);
                CHECK(stats.offsetBytes + 4 * half == stats.logicalBytes);
                CHECK(stats.allocatedBytes ==
                      (mode == Independent      ? stats.logicalBytes
                           : mode == ZeroOffset ? stats.zeroOffsetBytes
                                                : stats.offsetBytes));
                CHECK(stats.nonzeroOffsets == size_t(mode == Auto || mode == Offset));
                CHECK(!stats.fallbacks);
                auto const& a = tracked[left].placement;
                auto const& b = tracked[right].placement;
                CHECK(!a.OverlapsBytes(b));
                if (mode == Auto || mode == Offset)
                {
                    CHECK(a.owner == first && b.owner == first && a.offset == 0 && b.offset == half);
                    CHECK(a.OverlapsBytes(tracked[first].placement) && b.OverlapsBytes(tracked[joined].placement));
                }
            }
            // Two frames can be in flight. The third reuses the first command and fence slot.
            CHECK(r->GetFrameSwaps() == 2);
            for (int i = 0; i < 3; ++i)
                Examples_NewFrame(r);
            r->WaitForFrame();
            auto* values = r->DerefResource(output).Get<RHIBuffer*>()->Map<uint32_t>();
            for (uint32_t i = 0; i < 12; ++i)
                CHECK(values[i] == 10 * (i / 4) + i % 4 + 1);
        }
        Examples_ResetRenderer(ctx);
        std::fprintf(stderr, "Frame graph aliasing checks passed\n");
    }

    // One slot cycles through early scratch, Current, Previous next frame, then late scratch.
    // Using three fence slots also catches selecting bindings by sync index instead of frame parity.
    template <typename Desc>
    static void CheckTemporalAliasing(ExampleVulkanContext& ctx, Desc desc, bool async)
    {
        using enum RHIDeviceQueueType;
        constexpr bool image = std::is_same_v<Desc, RHITextureDesc>;
        constexpr uint32_t frames = 8;
        Examples_ResetRenderer(ctx, {.asyncCompute = async, .headlessFramesInFlight = 3});
        RHIAllocationGroup groups[] = {{Renderer::kBufferAllocationTag}, {Renderer::kTextureAllocationTag}};
        const size_t baseline = ctx.device->QueryMemoryDistribution(groups);
        const size_t buffers = groups[0].bytes, textures = groups[1].bytes;
        auto* r = ctx.renderer.get();
        r->BeginSetup();
        auto history = r->CreateTemporalResource("Ping-pong history", desc);
        ResourceHandle early = r->CreateResource("Early scratch", desc);
        ResourceHandle late = r->CreateResource("Late scratch", desc);
        auto output = r->CreateResource("Ping-pong readback",
                                        RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Readback,
                                                                   .hostAccess = RHIResourceHostAccess::ReadWrite,
                                                                   .coherent = true},
                                                      .usage = RHIBufferUsageBits::TransferDestination,
                                                      .size = frames * 12});
        auto range = RHITextureSubresourceRange::Create();
        auto write = [&](RHIDeviceQueueType queue, ResourceHandle h, uint32_t base, PassHandle after)
        {
            return r->CreatePass(
                "Write slot", queue, 0,
                [=](PassHandle p, Renderer* g)
                {
                    if (after != kInvalidHandle)
                        g->BindPass(p, after);
                    if constexpr (image)
                        g->BindTextureCopyDst(p, h, range);
                    else
                        g->BindBufferCopyDst(p, h);
                },
                [=](PassHandle, Renderer* g, RHICommandList* cmd)
                {
                    auto value = base + uint32_t(g->GetFrame());
                    if constexpr (image)
                        cmd->ClearColorImage(g->DerefResource(h).Get<RHITexture*>(), RHITextureLayout::TransferDst,
                                             {value / 255.f, 0, 0, 1}, range);
                    else
                        cmd->FillBuffer(g->DerefResource(h).Get<RHIBuffer*>(), value);
                });
        };
        auto read = [&](ResourceHandle h, uint32_t word, PassHandle after)
        {
            return r->CreatePass(
                "Read slot", Graphics, 0,
                [=](PassHandle p, Renderer* g)
                {
                    g->BindPass(p, after);
                    if constexpr (image)
                        g->BindTextureCopySrc(p, h, range);
                    else
                        g->BindBufferCopySrc(p, h);
                    g->BindBufferCopyDst(p, output);
                },
                [=](PassHandle, Renderer* g, RHICommandList* cmd)
                {
                    if (h == history.Previous() && !g->IsPreviousValid(history))
                        return;
                    auto* dst = g->DerefResource(output).Get<RHIBuffer*>();
                    const uint32_t offset = 12 * uint32_t(g->GetFrame()) + word * 4;
                    if constexpr (image)
                        cmd->CopyImageToBuffer(
                            g->DerefResource(h).Get<RHITexture*>(), RHITextureLayout::TransferSrc, dst,
                            {{{.dstBufferOffset = offset, .srcLayer = range.layer, .extent = {1, 1, 1}}}});
                    else
                        cmd->CopyBuffer(g->DerefResource(h).Get<RHIBuffer*>(), dst,
                                        {{{.dstOffset = offset, .size = 4}}});
                });
        };
        auto first = write(Graphics, early, 10, kInvalidHandle);
        auto before = read(early, 0, first);
        auto prior = read(history.Previous(), 1, before);
        auto current = write(Compute, history.Current(), 70, prior);
        auto last = write(Compute, late, 130, current);
        read(late, 2, last);
        r->EndSetup();

        desc.resource.isAlias = true;
        auto requirements = ctx.device->GetMemoryRequirements(desc);
        auto const& stats = r->GetTransientMemoryStats();
        // Count each backing allocation once, including when scratch aliases both history slots.
        const size_t readbackBytes = r->GetTrackedResources()[output].placement.bytes;
        CHECK(ctx.device->QueryMemoryDistribution(groups) == baseline + stats.allocatedBytes);
        CHECK(groups[0].bytes == buffers + (image ? readbackBytes : stats.allocatedBytes));
        CHECK(groups[1].bytes == textures + (image ? stats.allocatedBytes - readbackBytes : 0));
        if (!requirements.dedicated)
        {
            CHECK(stats.rotatingAliases == 2 && !stats.fallbacks);
            CHECK(stats.allocatedBytes + requirements.size == stats.exclusiveHistoryBytes);
            CHECK(r->GetTrackedResources()[early].Alternates() && r->GetTrackedResources()[late].Alternates());
            const auto tracked = r->GetTrackedResources();
            CHECK(tracked[early].placement.owner == history.Current());
            CHECK(tracked[late].placement.owner == history.Previous());
            CHECK(!tracked[early].placement.OverlapsBytes(tracked[late].placement));
        }
        for (uint32_t i = 0; i < frames; ++i)
        {
            if (i == 3)
                r->InvalidateTemporalResource(history);
            CHECK(r->IsPreviousValid(history) == (i != 0 && i != 3));
            Examples_NewFrame(r);
        }
        r->WaitForFrame();
        auto* values = r->DerefResource(output).Get<RHIBuffer*>()->Map<uint32_t>();
        for (uint32_t i = 0; i < frames; ++i)
        {
            auto expected = [](uint32_t value) { return image ? (0xff000000u | value) : value; };
            CHECK(values[3 * i] == expected(10 + i));
            if (i != 0 && i != 3)
                CHECK(values[3 * i + 1] == expected(70 + i - 1));
            CHECK(values[3 * i + 2] == expected(130 + i));
        }
    }

    // Setup-only graphs. Submission order supplies no cross-queue edge and a writer
    // of one mip cannot initialize another mip of the same history.
    static void CheckTemporalExclusions(ExampleVulkanContext& ctx)
    {
        using enum RHIDeviceQueueType;
        for (bool missingMip : {false, true})
        {
            Examples_ResetRenderer(ctx);
            auto* r = ctx.renderer.get();
            if (!missingMip && !r->IsAsyncComputeEnabled())
                continue;
            r->BeginSetup();
            const RHITextureDesc desc{.usage = RHITextureUsageBits::TransferSource |
                                          RHITextureUsageBits::TransferDestination,
                                      .extent = {64, 64, 1},
                                      .format = RHIResourceFormat::R8G8B8A8Unorm,
                                      .mipLevels = 2};
            auto history = r->CreateTemporalResource("History", desc);
            auto scratch = r->CreateResource("Scratch", desc);
            auto mip0 = RHITextureSubresourceRange::Create();
            auto mip1 = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color, 1);
            auto first = r->CreatePass(
                "Scratch", Graphics, 0, [=](PassHandle p, Renderer* g) { g->BindTextureCopyDst(p, scratch, mip0); },
                FRecordDefault{});
            r->CreatePass(
                "Update history", Compute, 0,
                [=](PassHandle p, Renderer* g)
                {
                    if (missingMip)
                        g->BindPass(p, first);
                    else
                        g->OrderPassSubmission(p, first);
                    g->BindTextureCopySrc(p, history.Previous(), missingMip ? mip1 : mip0);
                    g->BindTextureCopyDst(p, history.Current(), mip0);
                },
                FRecordDefault{});
            r->EndSetup();
            auto tracked = r->GetTrackedResources();
            CHECK(tracked[scratch].lifetime.EndsBefore(tracked[history.Current()].lifetime) == missingMip);
            CHECK(!tracked[scratch].aliasesMemory && !r->GetTransientMemoryStats().rotatingAliases);
        }
    }

#if FOUNDATION_WITH_FSR
    // Compare the linear HDR output before tonemapping. Three in-flight slots deliberately
    // disagree with the two history slots, including across a reset on an odd dispatch.
    static void CheckFSRHistory(ExampleVulkanContext& ctx, GPUScene& gpu)
    {
        constexpr RHIExtent2D input{128, 96}, target{192, 144};
        constexpr size_t pixels = target.x * target.y;
        constexpr float seconds = 1.f / 60.f;
        Vector<float> reference(GLOBAL_ALLOC);
        for (auto mode : {TransientMemoryMode::Independent, TransientMemoryMode::Auto})
        {
            Examples_ResetRenderer(ctx, {.transientMemory = mode, .headlessFramesInFlight = 3});
            auto* r = ctx.renderer.get();
            RendererConfig cfg{.viewFlags = {}, .temporalReconstruction = true, .renderExtent = input};
            RendererUBO ubo{};
            FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1)};
            RendererOutputs out;
            r->BeginSetup();
            auto resources = CreateGPUSceneRendererResources(r, &gpu);
            BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
            Postprocess::FeatureContext stack{r, resources, out};
            Postprocess::BuildFSRUpscale(stack, &ubo, target, &seconds);
            CHECK(out.aovFormat == RHIResourceFormat::R16G16B16A16SignedFloat);
            auto image = stack.color;
            auto readback = r->CreateResource("FSR readback",
                RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Readback,
                                           .hostAccess = RHIResourceHostAccess::ReadWrite, .coherent = true},
                              .usage = RHIBufferUsageBits::TransferDestination, .size = pixels * 4 * sizeof(uint16_t)});
            r->CreatePass("Capture FSR", RHIDeviceQueueType::Graphics, 0,
                [=](PassHandle p, Renderer* g)
                {
                    g->MakePassUncullable(p);
                    g->BindTextureCopySrc(p, image, RHITextureSubresourceRange::Create());
                    g->BindBufferCopyDst(p, readback);
                },
                [=](PassHandle, Renderer* g, RHICommandList* cmd)
                {
                    cmd->CopyImageToBuffer(g->DerefResource(image).Get<RHITexture*>(), RHITextureLayout::TransferSrc,
                        g->DerefResource(readback).Get<RHIBuffer*>(),
                        {{{.srcLayer = {.aspect = RHITextureAspectFlagBits::Color, .layerCount = 1},
                           .extent = {target.x, target.y, 1}}}});
                });
            r->EndSetup();
            gpu.UpdateUBO(ubo);
            Examples_UpdateCameraUBO(ubo, r, camera, cfg);
            for (uint32_t frame = 0; frame < 8; ++frame)
            {
                if (frame == 3)
                    ++ubo.ptDenoiseHistoryEpoch;
                const auto jitter = Postprocess::FSRJitter(frame, input.x, target.x);
                UpdateRendererCameraUBO(ubo, frame, camera.view, camera.proj,
                                        jitter * float2(2.f / input.x, -2.f / input.y));
                Examples_NewFrame(r);
                r->WaitForFrame();
                auto* data = r->DerefResource(readback).Get<RHIBuffer*>()->Map<uint16_t>();
                for (size_t i = 0; i < pixels * 3; ++i)
                {
                    const float value = glm::unpackHalf1x16(data[4 * (i / 3) + i % 3]);
                    CHECK(std::isfinite(value));
                    if (mode == TransientMemoryMode::Independent)
                        reference.push_back(value);
                    else
                    {
                        float expected = reference[frame * pixels * 3 + i];
                        CHECK_MSG(std::abs(value - expected) <= .002f * std::max(1.f, expected),
                                  "FSR frame {} sample {}: {} vs {}", frame, i, value, expected);
                    }
                }
            }
        }
        Examples_ResetRenderer(ctx);
        std::fprintf(stderr, "FSR history checks passed\n");
    }
#endif

    void CheckStaticMeshLOD(ExampleVulkanContext& ctx)
    {
        using Result = GPUScene::Result;
        GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, {});
        auto box = Upload(gpu, Examples_MakeBoxMesh(1));
        auto sphere = Upload(gpu, Examples_MakeSphereMesh(.23f, 64, 32));
        auto commit = [&](bool nee) {
            auto t = gpu.BeginScene(3, 2, 1, false);
            t.instances[0] = {.scale = {2, 2, 1}, .resourceIndex = box.index};
            for (uint32_t i = 1; i <= 2; ++i)
                t.instances[i] = {.transform = {i == 1 ? -.6f : .6f, 0, 1.f},
                                  .materialIndex = 1, .resourceIndex = sphere.index};
            t.materials[0] = {.baseColorFactor = float4(1), .metallicFactor = 0, .roughnessFactor = 1};
            t.materials[1] = {.baseColorFactor = float4(1), .emissiveFactor = float3(10), .roughnessFactor = 1};
            t.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
            gpu.EndScene(t, nee ? to_integer(kDefaultGPUSceneUpdateFlags) : 0u);
        };
        commit(true);
        auto* r = ctx.renderer.get();
        RendererConfig cfg{.renderExtent = {64, 64}};
        cfg.ptNEEAT = false;
        cfg.lightSamplerMode = LightSampler::BVH;
        RendererUBO ubo{};
        ubo.ptMaxBounces = 1;
        ubo.ptSamplesPerPixel = 4;
        RendererOutputs out;
        r->BeginSetup();
        auto resources = CreateGPUSceneRendererResources(r, &gpu);
        Example_BuildExampleRenderer(ExampleRenderer::ProgressivePT, r, &ubo, resources, cfg, out);
        auto pixels = Examples_ReadbackColor(r, out.diffuse, cfg.renderExtent, sizeof(float4));
        r->EndSetup();
        auto render = [&]() {
            gpu.UpdateUBO(ubo);
            CHECK(ubo.emissiveClusters.count == 2 * gpu.GetInstance(2).emissiveClusterOffset);
            CHECK(gpu.GetInstance(1).emissiveClusterOffset == 0);
            CHECK(gpu.GetInstance(1).resourceOffset == gpu.GetInstance(2).resourceOffset);
            ubo.accumulatedFrames = 0;
            FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1)};
            Examples_UpdateCameraUBO(ubo, r, camera, cfg);
            Examples_NewFrame(r);
            r->WaitForFrame();
            auto* color = r->DerefResource(pixels).Get<RHIBuffer*>()->Map<float4>();
            double sum = 0;
            for (int y = 24; y < 40; ++y)
                for (int x = 24; x < 40; ++x)
                    sum += color[y * 64 + x].x;
            CHECK(std::isfinite(sum) && sum > 0);
            return ubo.emissiveClusters.count;
        };
        float active = -1;
        CHECK(gpu.QueryStaticMeshLOD(active) == Result::Ready && active == 0);
        CHECK(gpu.SetStaticMeshLOD(-1) == Result::InvalidInput);
        CHECK(gpu.SetStaticMeshLOD(std::numeric_limits<float>::quiet_NaN()) == Result::InvalidInput);
        CHECK(gpu.SetStaticMeshLOD(std::numeric_limits<float>::infinity()) == Result::InvalidInput);
        auto full = render();
        auto original = gpu.GetInstance(1).resourceOffset;
        auto revision = gpu.StaticMeshLODRevision();
        CHECK(gpu.SetStaticMeshLOD(.01f) == Result::InProgress);
        CHECK(gpu.Poll(0) == Result::InProgress);
        CHECK(gpu.SetStaticMeshLOD(.1f) == Result::InProgress);
        CHECK(gpu.QueryStaticMeshLOD(active) == Result::InProgress && active == 0);
        CHECK(render() == full); // A superseded batch cannot publish over the active scene.
        gpu.Join();
        CHECK(gpu.QueryStaticMeshLOD(active) == Result::Ready && active == .1f);
        CHECK(gpu.SetStaticMeshLOD(.1f) == Result::Ready);
        CHECK(gpu.StaticMeshLODRevision() == revision + 1 && gpu.GetInstance(1).resourceOffset != original);
        auto coarse = render();
        CHECK(coarse > 0 && coarse < full);
        commit(false);
        gpu.UpdateUBO(ubo);
        CHECK(!ubo.emissiveClusters.count && gpu.GetInstance(1).emissiveClusterOffset == UINT32_MAX);
        commit(true);
        CHECK(render() == coarse);
        CHECK(gpu.SetStaticMeshLOD(0) == Result::InProgress);
        gpu.Join();
        CHECK(gpu.QueryStaticMeshLOD(active) == Result::Ready && active == 0);
        CHECK(gpu.GetInstance(1).resourceOffset == original && render() == full);
        {
            uint32_t mask[] = {1, 1, 1};
            auto sky = gpu.GetLight(0);
            GPUScene bake(gpu, mask, {&sky, 1}, kDefaultGPUSceneUpdateFlags);
            CHECK(gpu.SetStaticMeshLOD(.1f) == Result::InvalidInput);
            CHECK(bake.QueryStaticMeshLOD(active) == Result::Ready && active == 0);
        }
        CHECK(gpu.SetStaticMeshLOD(.1f) == Result::InProgress);
        gpu.Join();
        CHECK(render() == coarse);
        Examples_ResetRenderer(ctx);
        std::fprintf(stderr, "Static BLAS LOD checks passed, emissive clusters %u -> %u -> %u\n", full, coarse, full);
    }

    void CheckProbes(ExampleVulkanContext& ctx)
    {
        CheckImplicitMeshlets(ctx);
        CheckMaterialCulling(ctx);
        CheckVisibilityResolve(ctx);
        CheckVisibilityLightmap(ctx);
        CheckAllocationUserData(ctx.device.Get());
        CheckFrameGraphLifetimes(ctx);
        CheckFrameGraphPriority(ctx);
        CheckFrameGraphSynchronization(ctx);
        CheckTransientMemory(ctx);
        CheckTemporalExclusions(ctx);
        for (bool async : {false, true})
        {
            CheckTemporalAliasing(
                ctx,
                RHIBufferDesc{.usage = RHIBufferUsageBits::TransferSource | RHIBufferUsageBits::TransferDestination,
                              .size = 65536},
                async);
            const uint32_t extent = async ? 128 : 64;
            CheckTemporalAliasing(ctx, RHITextureDesc{.usage = RHITextureUsageBits::TransferSource |
                                                              RHITextureUsageBits::TransferDestination,
                                                       .extent = {extent, extent, 1},
                                                       .format = RHIResourceFormat::R8G8B8A8Unorm}, async);
        }
        Examples_ResetRenderer(ctx);
        std::fprintf(stderr, "Frame graph ping-pong checks passed\n");
        Array<RHIAllocationGroup, 3> sceneGroups{
            {{GPUScene::kTextureAllocationTag}, {GPUScene::kBufferAllocationTag}, {GPUScene::kRTASAllocationTag}}};
        const size_t beforeScene = ctx.device->QueryMemoryDistribution(sceneGroups);
        const auto beforeGroups = sceneGroups;
        GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, {});
        CheckMappedTextureUpload(gpu);
        auto box = Upload(gpu, Examples_MakeBoxMesh(1));
        gpu.Join();
        const size_t withScene = ctx.device->QueryMemoryDistribution(sceneGroups);
        size_t sceneBytes = 0;
        for (size_t i = 0; i < sceneGroups.size(); ++i)
        {
            CHECK(sceneGroups[i].bytes > beforeGroups[i].bytes);
            sceneBytes += sceneGroups[i].bytes - beforeGroups[i].bytes;
        }
        CHECK(withScene == beforeScene + sceneBytes);
        CheckMaterialStreaming(ctx, gpu, box);
        CheckProbeAtlas(ctx, gpu, box);
        CheckProbeMasks(ctx, gpu, box);
        CheckSharedFaces();
        CheckCellVisibility(ctx, gpu, box);
        CheckLocalReflections(ctx, gpu, box);
        CheckProbeLighting(ctx, gpu, box);
        CheckGTAO(ctx, gpu, box);
        if (ctx.device->GetCapabilities().raytracingInline)
        {
            CheckStaticMeshLOD(ctx);
            CheckRasterHardShadows(ctx, gpu, box);
            CheckRasterSunOnlyShadows(ctx, gpu, box);
            CheckDirectReconstruction(ctx, gpu, box);
            CheckLightFeedback(ctx, gpu, box);
        }
        CheckPackedTAA(ctx, gpu, box);
        FProbeVolume a;
        a.grid = {{-1, -1, -1}, {1, 1, 1}, {2, 2, 2}};
        CHECK(a.SetFullCoverage());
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
        invalid = a.grid;
        invalid.axes[2] = invalid.axes[0];
        CHECK(!invalid.Size());
        CHECK(EncodeProbeVolume(a, bytes) && DecodeProbeVolume(bytes, b));
        uint32_t legacyVersion = FProbeVolume::FormatVersion - 1;
        std::memcpy(bytes.data() + sizeof(uint32_t), &legacyVersion, sizeof(legacyVersion));
        CHECK(!DecodeProbeVolume(bytes, b));
        CHECK(!DecodeProbeVolume({bytes.data(), 11}, b));
        ProbeVolumeHandle handle;
        CHECK(gpu.Upload(a, handle) == GPUScene::Result::Ready);
        auto commit = [&](bool active, float sky = 1.f, float sunAngle = 0.f, bool mapped = false, float azimuth = 0.f,
                          float tilt = 0.f, float albedo = 0.f)
        {
            auto t = gpu.BeginScene(1, 1, 2);
            if (active)
                t.probeField = handle;
            t.instances[0] = {.resourceIndex = box.index};
            t.materials[0] = {.baseColorFactor = {albedo, albedo, albedo, 1}, .roughnessFactor = 1};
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
        CHECK(first.probeVolumes.count == 1);
        auto directional = a;
        directional.transfer.resize(8);
        for (auto& t : directional.transfer)
        {
            t.sky[0] = packHalf1x16(.5f * sqrt(4 * pi<float>()));
            t.sky[2] = packHalf1x16(.3f * sqrt(4 * pi<float>() / 3));
        }
        gpu.Retire(handle);
        CHECK(gpu.Upload(directional, handle) == GPUScene::Result::Ready);
        commit(true);
        // V(w) = .5 + .3*w.z becomes .7 at roughness one.
        CheckProbePixels(ctx, gpu, {{32, 32, 179}, {42, 32, 179}});
#if FOUNDATION_WITH_FSR
        CheckFSRHistory(ctx, gpu);
#endif
        // The +Z face is a quarter of the way from the first X layer to the occluded second
        // layer. Expect .75 * .7 visibility here and open sky outside the oriented box.
        directional.grid = {{.4f, -1, -.125f}, {.8f, 1, .125f}, {2, 2, 2},
                            mat3(float3(0, 0, 1), float3(0, 1, 0), float3(-1, 0, 0))};
        for (size_t i = 1; i < directional.transfer.size(); i += 2)
            directional.transfer[i] = {};
        CHECK(EncodeProbeVolume(directional, bytes) && DecodeProbeVolume(bytes, directional));
        gpu.Retire(handle);
        CHECK(gpu.Upload(directional, handle) == GPUScene::Result::Ready);
        commit(true);
        CheckProbePixels(ctx, gpu, {{32, 32, 134}, {42, 32, 255}});
        // Both layers are valid. Keep the biased position outside the transition
        // band when checking the open and closed sky samples independently.
        directional.grid.lower.x = .42f;
        directional.grid.upper.x = .82f;
        directional.cells = {~0u};
        directional.validity = {255u};
        directional.samplePositions.resize(directional.probes.size());
        directional.cellVisibility.push_back({0x55, 0xaa, 0x55, 0xaa, 0x55, 0xaa, 0x55, 0xaa});
        gpu.Retire(handle);
        CHECK(gpu.Upload(directional, handle) == GPUScene::Result::Ready);
        commit(true);
        CheckProbePixels(ctx, gpu, {{32, 32, 179}});
        directional.grid.lower.x = .2f;
        directional.grid.upper.x = .6f;
        gpu.Retire(handle);
        CHECK(gpu.Upload(directional, handle) == GPUScene::Result::Ready);
        commit(true);
        CheckProbePixels(ctx, gpu, {{32, 32, 0}});

        // Three refined bricks surround an unrefined quadrant at x=y=0. At z=.5
        // all four center pixels should approach the open coarse field, including
        // the pixel in the diagonally opposite brick with two refined face neighbors.
        FProbeVolume corner;
        corner.grid = {{-1.5f, -1.5f, -.5f}, {1.5f, 1.5f, 1.5f}, {3, 3, 2}};
        CHECK(corner.SetFullCoverage());
        const auto baseCount = corner.grid.Size();
        corner.probes.resize(baseCount + 1);
        corner.transfer.resize(baseCount + 1);
        corner.validity = {(1u << (baseCount + 1)) - 1};
        corner.samplePositions.resize(corner.probes.size());
        for (uint32_t i = 0; i < baseCount; ++i)
            corner.transfer[i].sky[0] = packHalf1x16(sqrt(4 * pi<float>()));
        corner.cells = {~0u, 0, 1, 2};
        corner.bricks.resize(3);
        for (auto& brick : corner.bricks)
            std::fill_n(brick.index, 64, baseCount); // Uniform closed sky in the refined field.
        CHECK(corner.FinalizeSampling());
        CHECK(corner.brickNeighbors[2] == (1u << 9)); // Only the -X,-Y diagonal is missing.
        gpu.Retire(handle);
        CHECK(gpu.Upload(corner, handle) == GPUScene::Result::Ready);
        commit(true);
        CheckProbePixels(ctx, gpu, {{31, 31, 254}, {32, 31, 254}, {31, 32, 254}, {32, 32, 254}});

        // With all quadrants refined, the fine field has full support until its only probe is invalid.
        corner.cells[0] = 3;
        corner.bricks.resize(4);
        corner.bricks[3] = corner.bricks[0];
        CHECK(corner.FinalizeSampling());
        CHECK(std::ranges::all_of(corner.brickNeighbors, [](uint32_t mask) { return !mask; }));
        gpu.Retire(handle);
        CHECK(gpu.Upload(corner, handle) == GPUScene::Result::Ready);
        commit(true);
        CheckProbePixels(ctx, gpu, {{32, 32, 0}});
        corner.validity[0] &= ~(1u << baseCount);
        corner.cellVisibility.resize(corner.cells.size() + 27 * corner.bricks.size());
        for (auto& masks : corner.cellVisibility) masks.fill(255); // Invalid probes still have no support.
        CHECK(corner.FinalizeSampling());
        CHECK(corner.cellVisibility[0][0] == 255 && corner.cellVisibility.back()[7] == 0);
        gpu.Retire(handle);
        CHECK(gpu.Upload(corner, handle) == GPUScene::Result::Ready);
        commit(true);
        CheckProbePixels(ctx, gpu, {{32, 32, 254}});
        // Within a single grid, uncovered base cells use sky even when their
        // corners have valid (occluded) transfer. Check both sides of the mask.
        FProbeVolume partial;
        partial.grid = {{-1.25f, -1, -1}, {.75f, 1, 1}, {3, 2, 2}};
        partial.probes.resize(8);
        partial.transfer.resize(8);
        partial.sparse = FProbeSparseGrid::Build(partial.grid, Vector<uint3>({uint3(0)}, GLOBAL_ALLOC));
        gpu.Retire(handle);
        CHECK(gpu.Upload(partial, handle) == GPUScene::Result::Ready);
        commit(true);
        CheckProbePixels(ctx, gpu, {{32, 32, 255}});
        partial.sparse = FProbeSparseGrid::Build(partial.grid, Vector<uint3>({uint3(1, 0, 0)}, GLOBAL_ALLOC));
        gpu.Retire(handle);
        CHECK(gpu.Upload(partial, handle) == GPUScene::Result::Ready);
        commit(true);
        CheckProbePixels(ctx, gpu, {{32, 32, 0}});
        // Both distant tiles hash to the same slot in a four-entry table.
        // Distinguish their lighting, then move one cell within the second
        // tile and check that the resulting hole gets sky.
        constexpr uint32_t farTile = 1302;
        static_assert((ProbeTileHash(farTile, farTile, farTile) & 3) == 0);
        const uint3 farCell(farTile * 3);
        partial.grid = {float3(-.25f) - float3(farCell), float3(1.75f), farCell + 3u};
        partial.probes.resize(16);
        partial.transfer.resize(16);
        for (uint32_t i = 0; i < 8; ++i)
            partial.transfer[i].sky[0] = packHalf1x16(sqrt(4 * pi<float>()));
        for (uint32_t shift = 0; shift < 2; ++shift)
        {
            auto p = farCell + uint3(shift, 0, 0);
            partial.sparse = FProbeSparseGrid::Build(partial.grid, Vector<uint3>({uint3(0), p}, GLOBAL_ALLOC));
            CHECK(partial.CoarseTileCount() == 2 && partial.BaseCellAt(p) == 1);
            gpu.Retire(handle);
            CHECK(gpu.Upload(partial, handle) == GPUScene::Result::Ready);
            commit(true);
            CheckProbePixels(ctx, gpu, {{32, 32, shift ? 255 : 0}});
        }
        // Unsupported cells fall back to the open sky.
        corner.validity[0] = 0;
        CHECK(corner.FinalizeSampling());
        gpu.Retire(handle);
        CHECK(gpu.Upload(corner, handle) == GPUScene::Result::Ready);
        commit(true);
        CheckProbePixels(ctx, gpu, {{32, 32, 255}});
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
        CHECK(settings.precomputeRadianceTransfer && settings.surfaceCache && settings.guide == ProbeGuide::Receiver &&
              settings.lightSamplerMode == LightSampler::BVH);
        CHECK(settings.adaptiveTraining && settings.stopAtCacheRSE && settings.requiredConvergence == 99 && !settings.maxCellSamples);
        settings.adaptiveTraining = settings.stopAtCacheRSE = false;
        settings.requiredConvergence = 0;
        settings.guide = ProbeGuide::Uniform; // Reference for the guided PRT comparisons below.
        settings.precomputeRadianceTransfer = false; // Compare fixed SH against an unoccluded white sky.
        String error;
        {
            // Two 3x bricks share one face, as do the 9x bricks on either side
            // of their boundary. A disconnected box requests just base coverage.
            ProbePlacement boxes[]{
                {{{0, 0, 0}, {2, 1, 1}}, 1, 1},
                {{{.75f, .05f, .05f}, {1.25f, .3f, .3f}}, 2, 2},
                {{{4, 0, 0}, {5, 1, 1}}, 0, 0},
                {{{0, 0, 0}, {1, 1, 1}}, 0, 0}};
            auto cfg = settings;
            cfg.grid = {{0, 0, 0}, {5, 1, 1}, {6, 2, 2}};
            cfg.regions = boxes;
            cfg.samples = 256;
            cfg.surfaceCache = false;
            cfg.adaptive = true;
            cfg.subdivisionLevels = 2;
            constexpr uint32_t sharedCount = 20 + 100 + 100;
            FProbeVolume merged, reordered;
            CHECK_MSG(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, cfg, merged, error), "{}", error);
            CHECK(merged.Valid() && merged.probes.size() == sharedCount && merged.bricks.size() == 4);
            CHECK(merged.BaseCount() == 20 && merged.BaseCellCount() == 3 && merged.CoarseTileCount() == 2);
            CHECK(merged.BaseCellAt({2, 0, 0}) == ~0u && merged.BaseCellAt({4, 0, 0}) == 2);
            CHECK(merged.cells[0] == 0 && merged.cells[1] == 1 && merged.cells[2] == ~0u);
            CHECK(merged.children.size() == 54 && merged.children[2] == 2 && merged.children[27] == 3);
            CHECK(merged.bricks[0].index[7] == merged.bricks[1].index[4]);
            CHECK(merged.bricks[2].index[7] == merged.bricks[3].index[4]);
            CHECK(merged.BaseCorner(0, {1, 0, 0}) == merged.BaseCorner(1, {0, 0, 0}));
            Vector<unsigned char> encoded(GLOBAL_ALLOC);
            CHECK(EncodeProbeVolume(merged, bytes) && DecodeProbeVolume(bytes, reordered));
            CHECK(reordered.sparse->origins == merged.sparse->origins);
            std::ranges::reverse(boxes);
            CHECK(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, cfg, reordered, error));
            CHECK(EncodeProbeVolume(reordered, encoded) && encoded == bytes);
            // Even the lower bound on the mandatory lattice exceeds the 1 GiB file.
            auto huge = cfg;
            huge.grid = {float3(0), float3(30), uint3(31)};
            ProbePlacement required{huge.grid, 2, 2};
            huge.regions = {&required, 1};
            ProbeBake oversized;
            CHECK(!oversized.Begin(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, huge, error));
            CHECK(!oversized.Active() && error.find("1 GiB FAPV") != String::npos);

            // A logical lattice larger than 2^32 vertices must have the same
            // storage as the three occupied cells above.
            boxes[1] = {{float3(-4000), float3(-3999)}, 0, 0};
            cfg.grid = {float3(-4000), {2, 1, 1}, {4003, 4002, 4002}};
            cfg.precomputeRadianceTransfer = true;
            cfg.guide = ProbeGuide::Receiver;
            cfg.surfaceCache = cfg.collectDebug = true;
            auto stats = ProbeBaseLayout(cfg);
            CHECK(!cfg.grid.Size() && stats.probes == 20 && stats.cells == 3 && stats.tiles == 2);
            FProbeDebug sparseDebug;
            CHECK_MSG(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, cfg, merged, error, &sparseDebug),
                      "{}", error);
            CHECK(std::abs(sparseDebug.invCellSize - 18.f) < 1e-4f); // Half a 9x step, independent of the gap.
            CHECK(merged.Valid() && merged.probes.size() == sharedCount && merged.bricks.size() == 4);
            CHECK(merged.BaseCellAt(uint3(0)) == 0 && merged.BaseCellAt(uint3(4000)) == 1);
            CHECK(merged.BaseCellAt(uint3(1)) == ~0u && merged.BaseCellAt(uint3(2000)) == ~0u);
            CHECK(merged.BaseCellAt({4001, 4000, 4000}) == 2 && merged.cells[0] == ~0u);
            CHECK(EncodeProbeVolume(merged, encoded) && DecodeProbeVolume(encoded, reordered));
            CHECK(reordered.sparse->vertices == merged.sparse->vertices && reordered.CoarseTileCount() == 2);
            CHECK(!DecodeProbeVolume({encoded.data(), 155}, reordered));
            // Reject duplicate or out-of-bounds origins before accepting any indices.
            std::memcpy(encoded.data() + 156 + sizeof(uint3), encoded.data() + 156, sizeof(uint3));
            CHECK(!DecodeProbeVolume(encoded, reordered));
            std::memset(encoded.data() + 156, 0xff, sizeof(uint3));
            CHECK(!DecodeProbeVolume(encoded, reordered));
            cfg.surfaceCache = cfg.collectDebug = cfg.precomputeRadianceTransfer = false;
            cfg.guide = ProbeGuide::Uniform;

            // Exact contact with a neighboring third must not force another brick.
            boxes[0] = {{{0, 0, 0}, float3(1.f / 3.f)}, 2, 2};
            cfg.regions = {boxes, 1};
            cfg.grid = {{0, 0, 0}, {1, 1, 1}, {2, 2, 2}};
            CHECK_MSG(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, cfg, merged, error), "{}", error);
            CHECK(merged.bricks.size() == 2 && merged.children.size() == 27 && merged.children[0] == 1);

            // A narrow diagonal intersects seven cells, despite a 3x3 bounding box.
            mat3 axes = mat3_cast(angleAxis(quarter_pi<float>(), float3(0, 1, 0)));
            float3 center = transpose(axes) * float3(1.5f, .5f, 1.5f);
            float3 halfSize(1.75f, .3f, .05f);
            boxes[0] = {{center - halfSize, center + halfSize}, 0, 0};
            boxes[0].box.axes = axes;
            cfg.grid = {{0, 0, 0}, {3, 1, 3}, {4, 2, 4}};
            cfg.adaptive = false;
            CHECK_MSG(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, cfg, merged, error), "{}", error);
            CHECK(merged.BaseCount() == 28 && merged.BaseCellCount() == 7);
            for (uint32_t i = 0; i < 9; ++i)
                CHECK((merged.BaseCellAt({i % 3, 0, i / 3}) != ~0u) == (i > 0 && i < 8));
            CHECK(merged.bricks.empty() && merged.probes.size() == merged.BaseCount());
        }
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
        CHECK((a.bakeOptions & FProbeVolume::SurfaceCache) && (a.bakeOptions & FProbeVolume::LightBVH));
        settings.surfaceCache = false;
        settings.batchSize = 37;
        CHECK(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, settings, b, error));
        CHECK(!(b.bakeOptions & FProbeVolume::SurfaceCache));
        {
            ProbeBake async(ProbeBake::Execution::Async);
            auto start = [&]
            {
                CHECK(async.Begin(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, settings, error));
                PollBake(async, gpu, error, true);
                CHECK(async.InFlight() == 2 && !async.TracedPaths() && async.Progress() == 0);
            };
            CHECK(async.Begin(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, settings, error));
            async.Cancel(); // Setup may still be running.
            start();
            async.Cancel();
            CHECK(!async.Active() && !async.InFlight());
            start();
            commit(false, .25f);
            CHECK(!async.Advance(gpu, error) && !async.Active() && !error.empty());
            commit(false);
            start();
            PollBake(async, gpu, error);
            CHECK(async.TracedPaths() == settings.grid.Size() * settings.samples);
            FProbeVolume result;
            CHECK(async.Finish(result, error));
            CHECK(result.probes.size() == b.probes.size());
            CHECK(!std::memcmp(result.probes.data(), b.probes.data(), b.probes.size() * sizeof(FProbeSH)));
        }
        for (size_t i = 0; i < a.probes.size(); ++i)
            for (int j = 0; j < 27; ++j)
            {
                float v = glm::unpackHalf1x16(a.probes[i].rgb[j]);
                CHECK(std::abs(v - (j < 3 ? sqrt(4 * pi<float>()) : 0.f)) < .025f);
                CHECK(std::abs(v - glm::unpackHalf1x16(b.probes[i].rgb[j])) < .002f);
            }
        // Placement, pilot and visibility all span multiple readback slots.
        // The box makes each range distinct, including the partial final range.
        {
            auto spatial = settings;
            spatial.grid.counts = {17, 14, 12};
            spatial.contributors = {};
            spatial.samples = 256;
            spatial.adaptive = spatial.visibility = true;
            FProbeVolume reference, result;
            CHECK(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, spatial, reference, error));
            ProbeBake async(ProbeBake::Execution::Async);
            CHECK(async.Begin(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, spatial, error));
            PollBake(async, gpu, error);
            CHECK(async.Finish(result, error));
            Vector<unsigned char> encoded(GLOBAL_ALLOC);
            CHECK(EncodeProbeVolume(reference, bytes) && EncodeProbeVolume(result, encoded) && bytes == encoded);
        }
        // Bright empty sky has a constant DC visibility response in PRT. Check
        // stopping without retained diagnostics, including split 64-path blocks.
        {
            auto gather = settings;
            gather.precomputeRadianceTransfer = true;
            gather.samples = 1025;
            gather.maxGatherSamples = 2051;
            gather.targetGatherRSE = .01f;
            FProbeDebug stats;
            FProbeVolume gathered;
            CHECK(job.Begin(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, gather, error));
            while (!job.Complete())
                CHECK(job.Advance(gpu, error));
            CHECK(job.Finish(gathered, error, &stats));
            CHECK(stats.probes.empty() && stats.gatherConverged == 8 && stats.gatherLimited == 0);
            CHECK(stats.gatherTotal == 8 && stats.tracedPaths == 8 * 1088 && gathered.paths == 2051);
            CHECK(gathered.transfer.size() == 8);
            // Ensure early retirement packs every SH coefficient at the actual sample count.
            gather.samples = 1088;
            gather.targetGatherRSE = 0;
            gather.collectDebug = true; // Match the 37+27 reduction order in each block.
            FProbeVolume fixed;
            CHECK(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, gather, fixed, error));
            for (size_t i = 0; i < fixed.probes.size(); ++i)
                for (int k = 0; k < 9; ++k)
                    CHECK(fixed.transfer[i].sky[k] == gathered.transfer[i].sky[k]);
        }
        // The static stop must still wait for sixteen whole blocks even on a constant sky.
        {
            auto legacy = settings;
            legacy.adaptiveSampling = legacy.collectDebug = true;
            legacy.samples = 1537;
            FProbeVolume field;
            FProbeDebug debug;
            CHECK(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, legacy, field, error, &debug));
            CHECK(debug.tracedPaths == 8 * 1024);
            for (const auto& p : debug.probes)
                CHECK(p.samples == 1024);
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
        CHECK(transport.transfer.size() == 8 && transport.sun.size() == 8 && transport.ProbeValid(0));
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
        CheckSkySampling(ctx, gpu, box);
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
        // A grey convex box reflects exactly half the unit sky on every hit.
        // Exercise signed sky columns, all sun slots, and partial update/gather batches.
        commit(false, 0, 0, false, 0, 0, .5f);
        auto cached = settings;
        mask[0] = 1;
        cached.grid = {{-.2f, .7f, -.2f}, {.2f, 1.1f, .2f}, {2, 2, 2}};
        cached.samples = 8193;
        cached.bounces = 1;
        cached.batchSize = 37;
        cached.surfaceCache = true;
        FProbeVolume field;
        cached.collectDebug = cached.retainSurfaces = true;
        FProbeDebug debug;
        CHECK(job.Begin(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, cached, error));
        bool training = false, gathering = false;
        while (!job.Complete())
        {
            training |= StringView(job.StageName()) == "Training";
            gathering |= StringView(job.StageName()) == "Gathering";
            CHECK(job.Advance(gpu, error));
        }
        CHECK(training && gathering && job.Finish(field, error, &debug));
        CHECK(debug.probes.size() == field.probes.size() && !debug.surfaces.empty());
        CHECK(debug.trainingPaths == 4097 * field.probes.size());
        uint64_t reused = 0, hits = 0;
        for (auto& p : debug.probes)
        {
            CHECK(p.samples == cached.samples && p.gatherError > 0 && std::isfinite(p.gatherError));
            CHECK(p.reuse >= 0 && p.reuse <= 1);
            if (p.reuse > 0)
                CHECK(p.cacheError >= 0 && std::isfinite(p.cacheError));
            reused += uint32_t(std::round(p.reuse * p.samples));
        }
        for (auto& cell : debug.surfaces)
        {
            hits += cell.hits;
            if (cell.hits)
                CHECK(cell.tag && cell.samples >= 160 && cell.error >= 0 && std::isfinite(cell.error));
        }
        CHECK(reused && reused == hits);
        CHECK((field.bakeOptions & FProbeVolume::SurfaceCache) && !field.sun.empty() && !field.transfer.empty());
        CHECK(EncodeProbeVolume(field, bytes) && DecodeProbeVolume(bytes, field));
        for (size_t i = 0; i < field.probes.size(); ++i)
        {
            auto& t = field.transfer[i];
            float blocked = sqrt(4 * pi<float>()) - unpackHalf1x16(t.sky[0]);
            CHECK(blocked > .1f);
            CHECK(std::abs(unpackHalf1x16(t.bounce[0][0]) - .5f * blocked * .28209479f) < .002f);
            // Sky arriving after reflection from the top face is in the upper hemisphere.
            CHECK(unpackHalf1x16(t.bounce[1][0]) > 0);
            CHECK(unpackHalf1x16(t.bounce[0][3]) < 0);
            CHECK(field.probes[i].rgb[0] == 0);
            for (auto& response : field.sun[i].response)
                CHECK(unpackHalf1x16(response[0]) > 0);
        }
        // A half-reflecting box partitions a constant sky between visible
        // directions and reflected paths. Both sides must use the draw PDF.
        // Exercise split pilot/feedback blocks, all sun slots and a 1-ray tail.
        for (auto guide : {ProbeGuide::Transport, ProbeGuide::Relit, ProbeGuide::Receiver})
        {
            auto cfg = cached;
            cfg.guide = guide;
            cfg.retainSurfaces = false;
            cfg.surfaceCache = guide == ProbeGuide::Relit;
            FProbeVolume guided;
            FProbeDebug stats;
            CHECK(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, cfg, guided, error, &stats));
            CHECK(guided.Valid() && stats.tracedPaths == stats.trainingPaths + 8 * cfg.samples);
            // This volume is entirely above the box, so even visible hits
            // have zero runtime weight. The guide must fall back to Relit.
            CHECK(!stats.receiverHits && !stats.receiverProbes);
            CHECK(stats.trainingPaths == (cfg.surfaceCache ? debug.trainingPaths : 0));
            CHECK(std::memcmp(field.transfer.data(), guided.transfer.data(), sizeof(FProbeTransfer) * 8));
            for (size_t i = 0; i < guided.probes.size(); ++i)
            {
                const auto& t = guided.transfer[i];
                float visible = unpackHalf1x16(t.sky[0]);
                float total = visible + 2 * unpackHalf1x16(t.bounce[0][0]) / .28209479f;
                CHECK(std::abs(total - sqrt(4 * pi<float>())) < .06f);
                CHECK(std::abs(visible - unpackHalf1x16(field.transfer[i].sky[0])) < .06f);
                CHECK(unpackHalf1x16(t.bounce[1][0]) > 0 && unpackHalf1x16(t.bounce[0][3]) < 0);
                for (auto& response : guided.sun[i].response)
                    CHECK(unpackHalf1x16(response[0]) > 0);
            }
        }
        // Include the top face, and compare against the same Relit prior.
        // Only the gather may change. Placement, masks and path counts may not.
        {
            auto cfg = cached;
            cfg.retainSurfaces = cfg.surfaceCache = false;
            cfg.grid = {{-.65f, .25f, -.65f}, {.65f, 1.25f, .65f}, {4, 4, 4}};
            cfg.samples = 1025;
            cfg.adaptive = true;
            cfg.subdivisionLevels = 2;
            cfg.guide = ProbeGuide::Receiver;
            FProbeVolume guided, relit;
            FProbeDebug stats;
            ProbeBake async(ProbeBake::Execution::Async);
            CHECK(async.Begin(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, cfg, error));
            PollBake(async, gpu, error);
            CHECK(async.Finish(guided, error, &stats));
            CHECK(guided.Valid() && !guided.bricks.empty() && !guided.cellVisibility.empty());
            CHECK(stats.receiverProbes > 0 && stats.receiverHits >= stats.receiverProbes &&
                  stats.receiverHits <= stats.receiverProbes * 64);
            cfg.guide = ProbeGuide::Relit;
            FProbeDebug control;
            CHECK(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, cfg, relit, error, &control));
            CHECK(stats.tracedPaths == control.tracedPaths && guided.probes.size() == relit.probes.size());
            CHECK(guided.cellVisibility.size() == relit.cellVisibility.size() &&
                  std::equal(guided.cellVisibility.begin(), guided.cellVisibility.end(), relit.cellVisibility.begin()));
            CHECK(std::memcmp(guided.transfer.data(), relit.transfer.data(), guided.transfer.size() * sizeof(FProbeTransfer)));
        }
        // Direct surface continuations must preserve the same unit-sky response,
        // including for a partial final wave and a separate refinement budget.
        auto adaptive = cached;
        adaptive.adaptiveTraining = true;
        adaptive.initialTrainingSamples = 257;
        adaptive.trainingSamples = 4097;
        adaptive.maxCellSamples = 1024;
        adaptive.targetCacheRSE = .02f;
        adaptive.samples = 1025;
        CHECK(job.Begin(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, adaptive, error));
        bool refined = false;
        float initialError = -1;
        for (int step = 0; !job.Complete(); ++step)
        {
            CHECK(step < 512);
            if (!refined && StringView(job.StageName()) == "Refining cache")
            {
                refined = true;
                initialError = job.CacheRSE();
            }
            auto progress = job.Progress();
            CHECK(job.Advance(gpu, error) && job.Progress() >= progress && job.Progress() <= 1);
        }
        CHECK(refined && initialError > 0 && job.Finish(field, error, &debug));
        CHECK(debug.cacheRSE >= 0 && debug.cacheRSE < initialError);
        CHECK(debug.refinementPaths && debug.trainingPaths <= 4097 * field.probes.size());
        CHECK(debug.trainingPaths - debug.refinementPaths == 257 * field.probes.size());
        hits = 0;
        for (auto& cell : debug.surfaces)
        {
            CHECK(cell.samples <= adaptive.maxCellSamples);
            hits += cell.hits;
        }
        CHECK(hits);
        for (size_t i = 0; i < field.probes.size(); ++i)
        {
            CHECK(debug.probes[i].samples == adaptive.samples);
            auto& t = field.transfer[i];
            float blocked = sqrt(4 * pi<float>()) - unpackHalf1x16(t.sky[0]);
            CHECK(std::abs(unpackHalf1x16(t.bounce[0][0]) - .5f * blocked * .28209479f) < .002f);
        }
        // A non-editor bake must still measure moments without retaining diagnostics.
        adaptive.collectDebug = adaptive.retainSurfaces = false;
        adaptive.maxCellSamples = 64;
        CHECK(job.Begin(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, adaptive, error));
        while (!job.Complete())
            CHECK(job.Advance(gpu, error));
        CHECK(job.Finish(field, error, &debug) && debug.surfaces.empty() && debug.probes.empty());
        CHECK(debug.cacheRSE >= 0 && debug.refinementPaths && debug.trainingPaths < 4097 * field.probes.size());
        // In target mode a stale path budget must neither shorten the pilot nor
        // stop refinement. Test convergence, immediate success and the safety cap.
        auto target = adaptive;
        target.stopAtCacheRSE = true;
        target.trainingSamples = 1;
        target.maxCellSamples = 4096;
        target.samples = 65;
        auto runTarget = [&](float tolerance)
        {
            target.targetCacheRSE = tolerance;
            CHECK(job.Begin(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, target, error));
            CHECK(job.Progress() < 0 && job.TargetCacheRSE() == tolerance);
            uint64_t previousPaths = 0;
            for (int step = 0; !job.Complete(); ++step)
            {
                CHECK(step < 512);
                CHECK(job.TracedPaths() >= previousPaths);
                previousPaths = job.TracedPaths();
                if (StringView(job.StageName()) == "Gathering")
                    CHECK(job.Progress() >= 0 && job.Progress() <= 1);
                CHECK(job.Advance(gpu, error));
            }
            CHECK(job.Finish(field, error, &debug) && field.paths == 65);
            CHECK(debug.trainingPaths - debug.refinementPaths == target.initialTrainingSamples * field.probes.size());
            CHECK(debug.targetCacheRSE == tolerance);
            CHECK(debug.absoluteTrainingTolerance == (target.requiredConvergence ? target.absoluteTrainingTolerance : 0.f));
            CHECK(debug.tracedPaths == debug.trainingPaths +
                  (target.samples + (target.requiredConvergence ? 64u : 0u)) * field.probes.size());
            CHECK(previousPaths <= debug.tracedPaths);
        };
        target.initialTrainingSamples = 4097;
        runTarget(1.f);
        CHECK(debug.ReachedTarget() && !debug.refinementPaths);
        target.initialTrainingSamples = 257;
        runTarget(1.f);
        CHECK(debug.ReachedTarget() && debug.refinementPaths); // Initially below the sun lookup threshold.
        runTarget(initialError * .6f);
        CHECK(debug.ReachedTarget() && debug.refinementPaths);
        target.maxCellSamples = 64;
        runTarget(.01f);
        CHECK(!debug.ReachedTarget() && debug.cacheRSE > .01f && debug.refinementPaths);
        // Relative errors are propagated through the pilot's grouped, RGB-weighted
        // cache links. Check nearest rank, fractional coverage and trace accounting.
        FProbeConvergence quorum{.requiredPercent = 75, .converged = 5, .total = 8};
        CHECK(!quorum.Reached());
        ++quorum.converged;
        CHECK(quorum.Reached());
        target.requiredConvergence = 75;
        target.maxCellSamples = 0; // Uncapped refinement must still reach the target.
        target.collectDebug = target.retainSurfaces = true;
        runTarget(.03f);
        auto c = debug.convergence;
        CHECK(c.total && c.converged && c.requiredPercent == 75 && debug.ReachedTarget());
        CHECK(c.percentileRSE >= 0 && c.percentileRSE <= .03f && debug.refinementPaths);
        CHECK(debug.probeRSE.size() == field.probes.size() && !debug.surfaces.empty());
        CHECK(debug.convergedPerTile.size() == c.total); // One square per mapped probe on this small grid.
        uint32_t convergedTiles = 0;
        for (auto count : debug.convergedPerTile)
        {
            CHECK(count <= 1);
            convergedTiles += count;
        }
        CHECK(convergedTiles == c.converged);
        auto errors = debug.probeRSE;
        std::sort(errors.begin(), errors.end(), [](float x, float y) { return (x < 0 ? 1e30f : x) < (y < 0 ? 1e30f : y); });
        CHECK(errors[(75 * c.total + 99) / 100 - 1] == c.percentileRSE);
        // At the same cell limit, the absolute allowance can satisfy a tight relative target.
        target.maxCellSamples = 256;
        target.absoluteTrainingTolerance = 1.f;
        runTarget(.0001f);
        CHECK(debug.ReachedTarget());
        target.absoluteTrainingTolerance = 0.f;
        runTarget(.0001f);
        CHECK(!debug.ReachedTarget() && debug.convergence.percentileRSE > .0001f);
        target.maxCellSamples = 48; // Ineligible for the sun lookup.
        target.collectDebug = target.retainSurfaces = false;
        runTarget(.01f);
        CHECK(!debug.ReachedTarget() && debug.convergence.converged == 0 && debug.convergence.total == c.total);
        CHECK(debug.convergence.percentileRSE < 0 && debug.probeRSE.empty());
        // An explicit training budget can exceed the gather budget and end in a partial batch.
        cached.visibility = cached.retainSurfaces = false;
        cached.samples = 65;
        cached.trainingSamples = 137;
        CHECK(job.Begin(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, cached, error));
        while (StringView(job.StageName()) == "Training")
            CHECK(job.Advance(gpu, error));
        CHECK(std::abs(job.Progress() - 137.f / 202.f) < 1e-5f);
        while (!job.Complete())
            CHECK(job.Advance(gpu, error));
        CHECK(job.Finish(field, error, &debug));
        CHECK(debug.trainingPaths == 137 * field.probes.size() && field.paths == 65);
        for (auto& p : debug.probes)
            CHECK(p.samples == 65);
        commit(false);
        settings.precomputeRadianceTransfer = settings.visibility = false;
        settings.sunHalfArc = 0;
        // Move all probes inside the black box. Nothing escapes or reflects.
        mask[0] = 1;
        settings.grid.lower = float3(-.2f);
        settings.grid.upper = float3(.2f);
        settings.samples = 65;
        auto shortBake = settings;
        shortBake.collectDebug = true;
        shortBake.surfaceCache = false;
        shortBake.trainingSamples = 137;
        CHECK(job.Begin(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, shortBake, error));
        while (!job.Complete())
            CHECK(job.Advance(gpu, error));
        CHECK(job.Finish(b, error, &debug));
        CHECK(!debug.trainingPaths && debug.surfaces.empty() && !debug.invCellSize && debug.probes.size() == b.probes.size());
        for (auto& p : debug.probes)
            CHECK(p.samples == 65 && p.gatherError < 0 && p.cacheError < 0 && p.reuse < 0);
        for (auto& probe : b.probes)
            for (auto h : probe.rgb)
                CHECK(glm::unpackHalf1x16(h) == 0);
        // Black enclosed probes have no relative estimate. The explicit gather
        // target overrides legacy static sampling and terminates at the cap.
        auto darkGather = shortBake;
        darkGather.adaptiveSampling = true;
        darkGather.targetGatherRSE = .01f;
        darkGather.maxGatherSamples = 1153;
        CHECK(job.Begin(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, darkGather, error));
        while (!job.Complete())
            CHECK(job.Advance(gpu, error));
        CHECK(job.Finish(b, error, &debug));
        CHECK(debug.gatherTotal == b.probes.size() && !debug.gatherConverged && debug.gatherLimited == debug.gatherTotal);
        for (const auto& p : debug.probes)
            CHECK(p.samples == 1153 && p.gatherError < 0);
        // Alternate probes inside the black box with probes in open sky. The
        // survivors cross a submission boundary after compaction, then the final
        // partial chunk reuses all scratch. Compare stable IDs with a fixed run.
        for (auto guide : {ProbeGuide::Uniform, ProbeGuide::Transport, ProbeGuide::Receiver})
        {
            auto mixed = darkGather;
            bool guided = guide != ProbeGuide::Uniform;
            mixed.precomputeRadianceTransfer = guided;
            mixed.guide = guide;
            mixed.grid = {{0, -.2f, -.2f}, {1.2f, .2f, .2f}, {2, 33, 32}};
            mixed.samples = 1025;
            mixed.batchSize = 37;
            mixed.targetGatherRSE = .25f;
            mixed.maxGatherSamples = 1665;
            FProbeVolume adaptiveField, reference;
            CHECK(job.Begin(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, mixed, error));
            uint32_t steps = 0;
            while (!job.Complete())
            {
                float progress = job.Progress();
                CHECK(job.Advance(gpu, error) && job.Progress() >= progress && job.Progress() <= 1);
                ++steps;
            }
            CHECK(job.Finish(adaptiveField, error, &debug));
            uint32_t half = mixed.grid.Size() / 2;
            CHECK(steps < 32 && debug.gatherConverged == half && debug.gatherLimited == half);
            CHECK(debug.tracedPaths == uint64_t(half) * (1088 + mixed.maxGatherSamples));
            ProbeBake async(ProbeBake::Execution::Async);
            FProbeDebug stats;
            CHECK(async.Begin(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, mixed, error));
            PollBake(async, gpu, error);
            CHECK(async.Finish(reference, error, &stats));
            CHECK(stats.tracedPaths == debug.tracedPaths && stats.gatherConverged == half && stats.gatherLimited == half);
            CHECK(stats.probes.size() == debug.probes.size() && reference.probes.size() == adaptiveField.probes.size());
            CHECK(!std::memcmp(reference.probes.data(), adaptiveField.probes.data(),
                               reference.probes.size() * sizeof(FProbeSH)));
            if (guided)
                CHECK(!std::memcmp(reference.transfer.data(), adaptiveField.transfer.data(),
                                   reference.transfer.size() * sizeof(FProbeTransfer)));
            for (size_t i = 0; i < stats.probes.size(); ++i)
                CHECK(stats.probes[i].samples == debug.probes[i].samples);
            mixed.adaptiveSampling = false;
            mixed.targetGatherRSE = 0;
            mixed.samples = 1088;
            CHECK(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, mixed, reference, error));
            for (uint32_t i = 0; i < mixed.grid.Size(); ++i)
            {
                CHECK(debug.probes[i].samples == (i % 2 ? 1088 : mixed.maxGatherSamples));
                CHECK(!std::memcmp(&adaptiveField.probes[i], &reference.probes[i], sizeof(FProbeSH)));
                if (guided)
                    CHECK(!std::memcmp(&adaptiveField.transfer[i], &reference.transfer[i], sizeof(FProbeTransfer)));
            }
        }
        target = shortBake;
        target.absoluteTrainingTolerance = 0.f;
        target.requiredConvergence = 99;
        target.maxCellSamples = 0;
        target.surfaceCache = target.adaptiveTraining = target.stopAtCacheRSE = true;
        target.initialTrainingSamples = 257;
        runTarget(.5f);
        CHECK(!debug.ReachedTarget() && debug.cacheRSE < 0);
        settings.visibility = true;
        CHECK(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, settings, b, error));
        CHECK(b.validity.size() == 1 && !b.validity[0]);
        CHECK(b.cellVisibility.empty() && b.cellValidity.size() == 1 && b.cellValidity[0] == 0);
        CHECK(EncodeProbeVolume(b, bytes) && DecodeProbeVolume(bytes, b));
        CHECK(b.cellValidity.size() == 1 && b.cellValidity[0] == 0);
        b.cells[0] = 1;
        CHECK(!b.Valid());

        // On either side of the +X face the nearest of the 256 rays has |x:y:z| = 15:1:0.
        // The old 8x8 tile center (7:1:0) would apply the hit distance along a different ray.
        for (float x : {.48f, .52f})
        {
            auto placement = shortBake;
            placement.visibility = true;
            placement.adaptive = false;
            placement.grid = {{x, 0, 0}, {x + 1, 1, 1}, {2, 2, 2}};
            CHECK(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, placement, b, error, &debug));
            const float3 ray = normalize(float3(15, 1, 0));
            const float3 expected = ray * (.12f + (.5f - x) / ray.x);
            CHECK(b.ProbeValid(0) && debug.relocations.size() == 8 && b.samplePositions.size() == 8);
            const float3 offset = debug.relocations[0];
            CHECK(offset.x > 0 && length(abs(offset) - expected) < 1e-5f);
            CHECK(length(b.samplePositions[0] - placement.grid.lower - offset) < 1e-5f);
            for (uint32_t i = 1; i < 8; ++i)
                CHECK(b.ProbeValid(i) && debug.relocations[i] == float3(0));
        }
        std::fprintf(stderr, "Probe virtual offset checks passed\n");

        // All eight invalid corners force subdivision, even without a lighting pilot.
        // These grid coordinates lie outside the cube. Rotating them puts the entire field inside.
        settings.grid = {{.54f, -.025f, -.025f}, {.59f, .025f, .025f}, {2, 2, 2},
                         mat3_cast(angleAxis(radians(45.f), float3(0, 1, 0)))};
        settings.adaptive = true;
        settings.subdivisionLevels = 2;
        CHECK(BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, settings, b, error, &debug));
        CHECK(debug.leafCells == 1 + 26 * b.bricks.size() && debug.uncoveredCells == debug.leafCells);
        CHECK(debug.disagreeingCells == 0 && debug.relocations.size() == b.probes.size());
        CHECK(b.Valid() && b.children.size() == 27 && b.bricks.size() == 28 && b.probes.size() == 1000);
        CHECK(b.cellVisibility.size() == 1 + 27 * b.bricks.size());
        CHECK(std::ranges::all_of(b.validity, [](auto bits) { return bits == 0; }));
        CHECK(EncodeProbeVolume(b, bytes) && DecodeProbeVolume(bytes, b) && b.children.size() == 27 &&
              b.grid == settings.grid);
        b.children[0] = 0; // Cannot reference a parent as a child.
        CHECK(!b.Valid());
        CheckEmissivePlacement(ctx, gpu, box);
        CheckSkyLipPlacement(ctx, gpu, box);
        CheckBeamPlacement(ctx, gpu, box);
        CheckColumnPlacement(ctx, gpu, box, .2f); // All eight octant centers inside.
        CheckColumnPlacement(ctx, gpu, box, .1f); // Centers outside, rays cross the column.
        CheckLightSelection(ctx, gpu, box);
        CheckBakeViewLights(ctx, gpu, box);
        CHECK(gpu.Upload(a, handle) == GPUScene::Result::Ready);
        commit(true);
        gpu.Reset();
        CHECK(!gpu.GetProbeVolumeCount() && gpu.Query(handle) == GPUScene::Result::InvalidHandle);
        std::fprintf(stderr, "Probe bake checks passed\n");
    }

    void ProfileRelighting(DemoScene& demo)
    {
        float original = demo.sky;
        auto start = SDL_GetTicksNS();
        for (int i = 0; i < 10; i++)
        {
            demo.sky = original + .01f * (i + 1);
            demo.Commit();
        }
        std::fprintf(stderr, "Probe profile changing sky CPU commit %.3f ms\n",
                     double(SDL_GetTicksNS() - start) * 1e-7);
        demo.sky = original;
        demo.Commit();
    }

    void ProfileLookup(Renderer* r, std::function<void(uint32_t)> const& prepareFrame)
    {
        Vector<Renderer::DebugGraphNode> nodes(GLOBAL_ALLOC);
        Vector<Renderer::DebugGraphEdge> edges(GLOBAL_ALLOC);
        r->DbgGetGraph(nodes, edges);
        Vector<double> times(GLOBAL_ALLOC);
        Vector<double> frames(GLOBAL_ALLOC), resolve(GLOBAL_ALLOC);
        for (int frame = 0; frame < 48; frame++)
        {
            prepareFrame(frame);
            r->BeginExecute();
            float ns = 0;
            auto stamps = r->DbgProfilePassTiming(r->GetSync(), ns);
            uint64_t first = UINT64_MAX, last = 0;
            ExampleMaterialTiming material;
            for (auto& node : nodes)
            {
                if (frame < 8 || !node.used || 2u * node.handle + 1 >= stamps.size())
                    continue;
                auto a = stamps[node.handle * 2], b = stamps[node.handle * 2 + 1];
                if (!a || b <= a)
                    continue;
                first = std::min(first, a);
                last = std::max(last, b);
                if (node.name == "Lighting" || node.name == "Probe debug")
                    times.push_back((b - a) * double(ns) * 1e-6);
                material.Add(node.name, a, b);
            }
            if (material.last > material.first)
                resolve.push_back((material.last - material.first) * double(ns) * 1e-6);
            if (last > first)
                frames.push_back((last - first) * double(ns) * 1e-6);
            r->ExecuteFrame();
            r->EndExecute();
        }
        for (auto* samples : {&frames, &resolve})
        {
            if (samples->empty()) continue;
            std::sort(samples->begin(), samples->end());
            std::fprintf(stderr, "Probe profile %s GPU median %.4f ms p95 %.4f ms (%zu frames)\n",
                         samples == &frames ? "graph" : "material total", (*samples)[samples->size() / 2],
                         (*samples)[(samples->size() - 1) * 95 / 100], samples->size());
        }
        if (!times.empty())
        {
            std::sort(times.begin(), times.end());
            std::fprintf(stderr, "Probe profile lighting pass GPU median %.4f ms (%zu frames)\n", times[times.size() / 2],
                         times.size());
        }
    }
} // namespace ProbeExample
