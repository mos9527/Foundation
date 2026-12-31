// --oit-grid-shading shades AVBOIT at the visibility grid resolution.
// Compare --transparency=stochastic|forward|avboit on panes, interwoven ribbons and nested shells.

#include <Asset/Importer/Curve.hpp>
#include <Renderer/Rasterizer/TAA.hpp>
#include <Renderer/Rasterizer/Transparency.hpp>
#include <Resource/Texture.hpp>
#include <algorithm>
#include <argh.h>
#include <cmath>
#include <cstring>
#include <glm/gtc/packing.hpp>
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
        GSAlphaMode alphaMode{GSAlphaMode::Stochastic};
        uint32_t layers{9};
        float alpha{.24f}, transmission{}, speed{18.f}, angle{};
        bool playing{}, accumulate{true};
        bool additive{}, mixedAdditive{}, unlit{};

        bool Additive(uint32_t id) const
        {
            return alphaMode == GSAlphaMode::Blended && (additive || (mixedAdditive && !(id & 1)));
        }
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

    void CheckBlendedProbes(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle plane)
    {
        FProbeVolume field;
        field.grid = {{-2, -2, -2}, {2, 2, 2}, {3, 3, 3}};
        CHECK(field.SetFullCoverage());
        field.probes.resize(field.grid.Size());
        for (auto& probe : field.probes) probe.rgb[0] = glm::packHalf1x16(1.f);
        ProbeVolumeHandle volume;
        CHECK(gpu.Upload(field, volume) == GPUScene::Result::Ready);
        auto scene = gpu.BeginScene(3, 3, 5);
        scene.probeField = volume;
        // Red comes only from APV; green exercises unfiltered analytic lighting.
        scene.lights[0] = {.flags = kGSLightTypeEnvironment};
        scene.lights[1] = {.flags = kGSLightTypeDirectional | to_integer(GSLightFlagsBits::UseShadow),
                           .color = kY, .power = 1, .direction = -kZ};
        for (uint32_t i = 0; i < 3; ++i)
        {
            scene.lights[2 + i] = {.flags = kGSLightTypePoint, .color = kY, .power = float(i + 1),
                                   .position = {float(i) - 1, 0, 1}};
            scene.instances[i] = {.transform = {0, 0, i == 0 ? -.5f : i == 1 ? 0.f : -.25f},
                                  .rotation = angleAxis(half_pi<float>(), kX), .materialIndex = i,
                                  .resourceIndex = plane.index};
        }
        scene.materials[0] = {.baseColorFactor = {0, 0, 0, 1}, .roughnessFactor = 1};
        scene.materials[1] = {.baseColorFactor = {1, 1, 1, .247f}, .roughnessFactor = 1,
                              .alphaMode = GSAlphaMode::Blended};
        scene.materials[2] = scene.materials[1];
        scene.materials[2].baseColorFactor.w = .5f;
        gpu.EndScene(scene, 0u);
        constexpr float visibility = (1 - .247f) * .5f;
        auto check = [&](RasterTransparency mode, bool debug, uint32_t samples = 1)
        {
            bool pick = false;
            RendererConfig cfg{.viewFlags = {}, .probeDebug = debug ? 5u : 0u, .temporalReconstruction = true,
                               .transparency = mode,
                               .rasterDebugQueues = debug ? kAllRasterQueues : 0u, .rasterPickActive = &pick,
                               .renderExtent = {64, 64}};
            const bool shadows = !debug && ctx.device->GetCapabilities().raytracingInline;
            if (shadows) cfg.viewFlags |= ViewFlagsBits::EnableRasterRTShadows;
            cfg.rasterShadowScalePercent = 100;
            cfg.rasterLocalLightSamples = samples;
            cfg.rasterDenoiser = RasterDenoiser::Raw;
            cfg.rasterNEEAT = false;
            RendererUBO ubo{};
            RendererOutputs out;
            auto* r = ctx.renderer.get();
            r->BeginSetup();
            auto resources = CreateGPUSceneRendererResources(r, &gpu);
            BuildGPUSceneUpdatePass(r, resources);
            BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
            auto ids = Examples_ReadbackRGBA8(r, debug ? out.instanceID : out.pickInstanceID, cfg.renderExtent);
            auto rgb = Examples_ReadbackColor(r, debug ? out.debugOutput : out.diffuse, cfg.renderExtent, debug ? 4 : 8);
            auto shadow = shadows ? Examples_ReadbackColor(r, out.directSpecular, cfg.renderExtent, 8) : kInvalidHandle;
            r->EndSetup();
            FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1)};
            Array<uint16_t, 64 * 64> previous{};
            bool lightingChanged = false;
            bool sawSun = false, sawLocal = false;
            for (int frame = 0; frame < 2; ++frame)
            {
                pick = frame == 1;
                gpu.UpdateUBO(ubo);
                Examples_UpdateCameraUBO(ubo, r, camera, cfg);
                Examples_NewFrame(r);
                r->WaitForFrame();
                auto* hit = r->DerefResource(ids).Get<RHIBuffer*>()->Map<uint32_t>();
                auto* color = r->DerefResource(rgb).Get<RHIBuffer*>()->Map<uint16_t>();
                auto* signal = shadows ? r->DerefResource(shadow).Get<RHIBuffer*>()->Map<uint16_t>() : nullptr;
                for (int y = 16; y < 48; ++y)
                    for (int x = 16; x < 48; ++x)
                    {
                        int i = 64 * y + x;
                        if (debug || pick) CHECK(hit[i] == 1);
                        if (debug) continue;
                        float red = glm::unpackHalf1x16(color[4 * i]);
                        CHECK_MSG(std::abs(red - .28209479f * (1 - visibility)) < .003f, "APV blend: {}", red);
                        if (frame) lightingChanged |= previous[i] != color[4 * i + 1];
                        previous[i] = color[4 * i + 1];
                        if (signal)
                        {
                            // At 1 spp a point-light draw casts no ray. The tiled case always traces the sun.
                            float value = glm::unpackHalf1x16(signal[4 * i + 3]);
                            bool sun = std::abs(value - visibility) < .002f;
                            CHECK_MSG(sun || (samples == 1 && value == 1.f), "Unexpected shadow visibility {}", value);
                            sawSun |= sun;
                            sawLocal |= !sun;
                        }
                    }
            }
            CHECK(!shadows || (sawSun && sawLocal == (samples == 1)));
            CHECK(debug || !samples || lightingChanged);
            Examples_ResetRenderer(ctx);
        };
        check(RasterTransparency::ForwardReference, false);
        check(RasterTransparency::AVBOIT, false);
        check(RasterTransparency::ForwardReference, false, 0);
        check(RasterTransparency::ForwardReference, true);
        Println("APV blended surface and shadow checks passed");
    }

    void CheckPathTracerCulling(ExampleVulkanContext& ctx)
    {
        GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, {});
        auto plane = Upload(gpu, Examples_MakePlaneMesh(1.5f));
        // Share one BLAS across opaque and transmissive instances. Only the material changes between frames.
        auto submit = [&](GSCullMode mode)
        {
            auto scene = gpu.BeginScene(4, 2, 1);
            scene.lights[0] = {.flags = kGSLightTypeEnvironment};
            scene.materials[0] = {.baseColorFactor = float4(1), .roughnessFactor = .5f, .ior = 1.5f, .cullMode = mode};
            scene.materials[1] = scene.materials[0];
            scene.materials[1].transmissionFactor = 1;
            for (uint32_t i = 0; i < 4; ++i)
                scene.instances[i] = {.transform = {2.f * i - 3, 0, 0}, .rotation = angleAxis(half_pi<float>(), kX),
                                      .scale = {i & 1 ? -1.f : 1.f, 1, 1}, .materialIndex = i / 2,
                                      .resourceIndex = plane.index};
            gpu.EndScene(scene, 0u);
        };
        for (auto tracer : {ExampleRenderer::ProgressivePT, ExampleRenderer::RealtimePT})
        {
            submit(GSCullMode::Back);
            auto* r = ctx.renderer.get();
            RendererConfig cfg{.viewFlags = ViewFlagsBits::BaseColor, .renderExtent = {128, 32},
                               .ptNEEAT = false, .ptSharc = false, .ptDenoise = false};
            RendererUBO ubo{};
            RendererOutputs out;
            r->BeginSetup();
            auto resources = CreateGPUSceneRendererResources(r, &gpu);
            Example_BuildExampleRenderer(tracer, r, &ubo, resources, cfg, out);
            auto result = Examples_ReadbackColor(r, out.diffuse, cfg.renderExtent, IsRealtimePT(tracer) ? 8 : 16);
            r->EndSetup();
            FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1), .fovY = 2 * std::atan(.5f)};
            for (auto mode : {GSCullMode::Back, GSCullMode::Front, GSCullMode::None})
            {
                if (mode != GSCullMode::Back) submit(mode);
                gpu.UpdateUBO(ubo);
                Examples_UpdateCameraUBO(ubo, r, camera, cfg);
                Examples_NewFrame(r);
                r->WaitForFrame();
                auto* buffer = r->DerefResource(result).Get<RHIBuffer*>();
                for (int i = 0; i < 4; ++i)
                {
                    int channel = 4 * (16 * 128 + i * 32 + 16);
                    float red = IsRealtimePT(tracer) ? glm::unpackHalf1x16(buffer->Map<uint16_t>()[channel])
                                                     : buffer->Map<float>()[channel];
                    bool visible = mode == GSCullMode::None || (mode == GSCullMode::Front) == bool(i & 1);
                    CHECK_MSG((red > .5f) == visible, "Tracer {}, cull mode {}, plane {}, red {}",
                              int(tracer), int(mode), i, red);
                }
            }
            Examples_ResetRenderer(ctx);
        }
        Println("Progressive and realtime path tracer face culling checks passed");
    }

    void CheckAlphaModes(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle plane, uint32_t opaque, uint32_t mask)
    {
        // Nine columns over a red backdrop. The two pairs on the right exchange the order
        // of a half-intensity additive light and a 50% black pane.
        auto scene = gpu.BeginScene(12, 12, 2);
        scene.lights[0] = {.flags = kGSLightTypeEnvironment, .color = kY, .power = 1};
        scene.lights[1] = {.flags = kGSLightTypeDirectional | to_integer(GSLightFlagsBits::UseShadow),
                           .color = kY, .power = 1, .direction = -kZ};
        auto m = scene.materials;
        for (uint32_t i = 0; i < 12; ++i)
        {
            float z = i == 11 ? -.5f : i >= 9 ? -.25f : 0;
            float x = i == 11 ? 0 : (2.f * (i >= 9 ? i - 3 : i) - 8) * (1 - z / 2);
            scene.instances[i] = {.transform = {x, 0, z}, .rotation = angleAxis(half_pi<float>(), kX),
                                  .materialIndex = i, .resourceIndex = plane.index};
            m[i] = {.baseColorFactor = {.5f, .5f, 0, .5f}, .emissiveFactor = .125f * kX,
                    .roughnessFactor = 1, .alphaMode = GSAlphaMode::Discard, .unlit = 1};
        }
        m[0].baseColorFactor.w = .499f;
        m[2].baseColorFactor.w = .501f;
        for (uint32_t i : {3u, 5u})
        {
            m[i] = {.baseColorTexture = mask, .baseColorFactor = {0, 1, 1, .5f}, .emissiveFactor = .5f * kX,
                    .transmissionFactor = .5f, .ior = 1, .alphaMode = GSAlphaMode::Discard,
                    .alphaCutoff = i == 3 ? .25f : .15f, .unlit = 1};
        }
        m[4] = {.baseColorTexture = opaque, .baseColorFactor = float4(1), .alphaMode = GSAlphaMode::Additive, .unlit = 1};
        m[6] = m[10] = {.baseColorFactor = {0, 0, 0, .5f}, .alphaMode = GSAlphaMode::Blended, .unlit = 1};
        m[7] = m[9] = {.baseColorFactor = {1, 0, 0, .5f}, .alphaMode = GSAlphaMode::Additive, .unlit = 1};
        m[8].baseColorFactor.w = m[8].alphaCutoff = 0;
        scene.instances[11].scale = {20, 1, 2};
        // A lit metallic value rounding to the unlit code must still receive shadows.
        m[11] = {.baseColorFactor = {0, 0, 0, 1}, .emissiveFactor = .25f * kX,
                 .metallicFactor = 1.f / 1023, .roughnessFactor = 1};
        gpu.EndScene(scene, 0u);
        CHECK(gpu.HasRasterAdditive() && gpu.GetInstance(4).rasterQueue == RasterQueue::Transparency);
        CHECK(gpu.GetInstance(1).rasterQueue == RasterQueue::Opaque && gpu.GetInstance(5).rasterQueue == RasterQueue::Transmission);

        auto check = [&](RasterTransparency mode, bool reduced, bool shadows,
                         RasterShadowCasters policy = RasterShadowCasters::Full)
        {
            auto* r = ctx.renderer.get();
            bool pick = true;
            RendererConfig cfg{.viewFlags = {}, .temporalReconstruction = true, .transparency = mode,
                               .oitGridShading = reduced, .frontLayer = RasterFrontLayer::Capture, .rasterPickActive = &pick, .renderExtent = {9 * 64, 64}};
            if (shadows) cfg.viewFlags |= ViewFlagsBits::EnableRasterRTShadows;
            cfg.rasterShadowScalePercent = 100;
            cfg.rasterShadowCasters = policy;
            cfg.rasterDenoiser = RasterDenoiser::Raw;
            cfg.rasterNEEAT = false;
            RendererUBO ubo{};
            RendererOutputs out;
            r->BeginSetup();
            auto resources = CreateGPUSceneRendererResources(r, &gpu);
            BuildGPUSceneUpdatePass(r, resources);
            BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
            CHECK(!gpu.GetRasterFrontQueues() && out.front.depth == kInvalidHandle);
            auto rgb = Examples_ReadbackColor(r, out.diffuse, cfg.renderExtent, 8);
            auto ids = Examples_ReadbackRGBA8(r, out.instanceID, cfg.renderExtent);
            auto picked = Examples_ReadbackRGBA8(r, out.pickInstanceID, cfg.renderExtent);
            auto signal = shadows ? Examples_ReadbackColor(r, out.directSpecular, cfg.renderExtent, 8) : kInvalidHandle;
            r->EndSetup();
            FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1), .fovY = 2 * std::atan(.5f)};
            constexpr float expected[]{.25f, .625f, .625f, .25f, .25f + 1.f / 3, .5f, .375f, .625f, .625f};
            for (int frame = 0; frame < 2; ++frame)
            {
                gpu.UpdateUBO(ubo);
                Examples_UpdateCameraUBO(ubo, r, camera, cfg);
                Examples_NewFrame(r);
                r->WaitForFrame();
                auto pixels = r->DerefResource(rgb).Get<RHIBuffer*>()->Map<uint16_t>();
                auto winners = r->DerefResource(ids).Get<RHIBuffer*>()->Map<uint32_t>();
                auto selection = r->DerefResource(picked).Get<RHIBuffer*>()->Map<uint32_t>();
                for (uint32_t i = 0; i < std::size(expected); ++i)
                {
                    uint32_t p = 32 * cfg.renderExtent.x + 64 * i + 32;
                    CHECK(winners[p] == (i == 1 || i == 2 || i == 8 ? i : 11u));
                    CHECK(selection[p] == (i == 0 || i == 3 ? 11u : i));
                    float red = glm::unpackHalf1x16(pixels[4 * p]);
                    CHECK_MSG(std::abs(red - expected[i]) < .002f, "Alpha mode {} column {}: {} vs {}",
                              uint32_t(mode), i, red, expected[i]);
                    if (shadows && i >= 3 && i <= 5)
                    {
                        auto direct = r->DerefResource(signal).Get<RHIBuffer*>()->Map<uint16_t>();
                        float visibility = glm::unpackHalf1x16(direct[4 * p + 3]);
                        // These three panes are cut-out glass, additive and half-transmitting glass.
                        // Changing the caster policy must leave camera coverage and picking intact.
                        float target = policy == RasterShadowCasters::ForceOpaque ? 0.f :
                                       policy == RasterShadowCasters::Full && i == 5 ? .5f : 1.f;
                        CHECK_MSG(std::abs(visibility - target) < .002f, "Caster policy {} column {}: {} vs {}",
                                  uint32_t(policy), i, visibility, target);
                    }
                }
            }
            Examples_ResetRenderer(ctx);
        };
        check(RasterTransparency::ForwardReference, false, false);
        check(RasterTransparency::AVBOIT, false, ctx.device->GetCapabilities().raytracingInline);
        if (ctx.device->GetCapabilities().raytracingInline)
            for (auto policy : {RasterShadowCasters::CutoutOnly, RasterShadowCasters::OpaqueOnly,
                                RasterShadowCasters::ForceOpaque, RasterShadowCasters::SkipTraversal})
                check(RasterTransparency::AVBOIT, false, true, policy);
        check(RasterTransparency::AVBOIT, true, false);
        Println("Discard, unlit, additive, transmission and picking checks passed");
    }

    ResourceHandle ReadOITBuffer(Renderer* r, ResourceHandle src, size_t bytes)
    {
        auto dst =
            r->CreateResource("OIT reference",
                              RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Readback,
                                                         .hostAccess = RHIResourceHostAccess::ReadWrite,
                                                         .coherent = true},
                                            .usage = RHIBufferUsageBits::TransferDestination,
                                            .size = bytes});
        r->CreatePass(
            "Capture OIT reference", RHIDeviceQueueType::Graphics, 0u,
            [=](PassHandle p, Renderer* g)
            {
                g->MakePassUncullable(p);
                g->BindBufferCopySrc(p, src);
                g->BindBufferCopyDst(p, dst);
            },
            [=](PassHandle, Renderer* g, RHICommandList* cmd)
            {
                cmd->CopyBuffer(g->DerefResource(src).Get<RHIBuffer*>(), g->DerefResource(dst).Get<RHIBuffer*>(),
                                {{{.size = bytes}}});
            });
        return dst;
    }

    void CheckFrontLayer(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle plane, uint32_t hole)
    {
        auto shell = Upload(gpu, Examples_MakeBoxMesh(1.25f));
        gpu.Join();
        constexpr RHIExtent2D size{325, 65}; // Partial tiles at both edges.
        constexpr uint32_t pixels = size.x * size.y, tileWidth = (size.x + 7) / 8;
        constexpr uint32_t tileCount = tileWidth * ((size.y + 7) / 8);
        enum { Wall, Blocker, Blocked, Far, Near, Pane, Glass, Shell, Rear, Hole, Zero, Unlit, Count };
        Array<uint32_t, Count> index;
        std::iota(index.begin(), index.end(), 0u);
        auto update = [&](int frame)
        {
            auto scene = gpu.BeginScene(Count, Count, 1);
            scene.lights[0] = {.flags = kGSLightTypeEnvironment, .color = kY, .power = 1};
            auto pane = [&](int id, float x, float z)
            {
                scene.instances[index[id]] = {.transform = {x * (1 - z / 2), 0, z},
                    .rotation = angleAxis(half_pi<float>(), kX), .materialIndex = uint32_t(id), .resourceIndex = plane.index};
                scene.materials[id] = {.baseColorFactor = {.25f, .5f, .75f, .5f}, .emissiveFactor = .03f * float(id) * kX,
                    .metallicFactor = .25f, .roughnessFactor = .375f, .ior = 1.375f,
                    .cullMode = GSCullMode::None, .alphaMode = GSAlphaMode::Blended};
            };
            pane(Wall, 0, -1);
            scene.instances[index[Wall]].scale = {15, 1, 3};
            pane(Blocker, -4, .25f);
            scene.materials[Wall].baseColorFactor.w = scene.materials[Blocker].baseColorFactor.w = 1;
            pane(Blocked, -4, 0);
            pane(Far, -2, 0);
            pane(Near, -2, .0001f);
            scene.instances[index[Near]].rotation = angleAxis(-half_pi<float>(), kX);
            pane(Pane, 0, 0);
            pane(Glass, 0, frame == 1 ? -.45f : 0);
            scene.instances[index[Glass]].rotation = angleAxis(.4f, kY) * angleAxis(half_pi<float>(), kX);
            scene.materials[Glass].transmissionFactor = .625f;
            pane(Shell, 2, 0);
            scene.instances[index[Shell]] = {.transform = {2, 0, 0}, .scale = {1, 1, .15f},
                                              .materialIndex = Shell, .resourceIndex = shell.index};
            pane(Rear, 4, 0);
            pane(Hole, 4, .1f);
            scene.materials[Hole].baseColorTexture = hole;
            scene.materials[Hole].transmissionFactor = .5f;
            scene.materials[Hole].alphaMode = GSAlphaMode::Discard;
            pane(Zero, 4, .2f);
            scene.materials[Zero].baseColorFactor.w = 0;
            pane(Unlit, 4, .3f);
            scene.materials[Unlit].unlit = 1;
            gpu.EndScene(scene, 0u);
        };

        for (int order = 0; order < 3; ++order)
        {
            if (order == 1) std::reverse(index.begin(), index.end());
            if (order == 2) std::shuffle(index.begin(), index.end(), std::mt19937(42));
            for (auto mode : {RasterTransparency::ForwardReference, RasterTransparency::AVBOIT})
            {
                Vector<uint32_t> reference(GLOBAL_ALLOC);
                for (auto front : {RasterFrontLayer::Off, RasterFrontLayer::Match})
                {
                    update(0);
                    auto* r = ctx.renderer.get();
                    bool pick = true;
                    RendererConfig cfg{.viewFlags = {}, .temporalReconstruction = true, .transparency = mode,
                                       .frontLayer = front, .rasterPickActive = &pick, .renderExtent = size};
                    RendererUBO ubo{};
                    RendererOutputs out;
                    r->BeginSetup();
                    auto resources = CreateGPUSceneRendererResources(r, &gpu);
                    BuildGPUSceneUpdatePass(r, resources);
                    BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
                    auto id = Examples_ReadbackRGBA8(r, out.instanceID, size);
                    auto depth = Examples_ReadbackColor(r, out.depth, size, 4, RHITextureAspectFlagBits::Depth);
                    auto pickID = Examples_ReadbackRGBA8(r, out.pickInstanceID, size);
                    auto pickDepth = Examples_ReadbackColor(r, out.pickDepth, size, 4, RHITextureAspectFlagBits::Depth);
                    auto diffuse = Examples_ReadbackColor(r, out.diffuse, size, 8);
                    auto specular = Examples_ReadbackColor(r, out.specular, size, 8);
                    ResourceHandle owners{}, depths{}, debug{}, tiles{}, base{}, normal{}, ior{};
                    if (front == RasterFrontLayer::Off)
                    {
                        CHECK(out.front.depth == kInvalidHandle && out.front.tiles == kInvalidHandle);
                    }
                    else
                    {
                        owners = Examples_ReadbackRGBA8(r, out.front.instance, size);
                        depths = Examples_ReadbackColor(r, out.front.depth, size, 4, RHITextureAspectFlagBits::Depth);
                        debug = Examples_ReadbackRGBA8(r, out.debugOutput, size);
                        tiles = ReadOITBuffer(r, out.front.tiles, tileCount * sizeof(uint32_t));
                        base = Examples_ReadbackColor(r, out.front.baseRoughness, size, 8);
                        normal = Examples_ReadbackColor(r, out.front.normalMetallicTransmission, size, 8);
                        ior = Examples_ReadbackColor(r, out.front.iorCoverage, size, 4);
                    }
                    r->EndSetup();
                    FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1), .fovY = 2 * std::atan(.5f)};
                    size_t offset = 0;
                    for (int frame = 0; frame < 3; ++frame)
                    {
                        if (frame) update(frame);
                        if (frame == 2)
                        {
                            camera.center.x = .125f;
                            ++ubo.ptDenoiseHistoryEpoch;
                        }
                        gpu.UpdateUBO(ubo);
                        Examples_UpdateCameraUBO(ubo, r, camera, cfg);
                        Examples_NewFrame(r);
                        r->WaitForFrame();
                        auto data = [&](ResourceHandle h) { return r->DerefResource(h).Get<RHIBuffer*>()->Map<uint32_t>(); };
                        for (auto h : {id, depth, pickID, pickDepth, diffuse, specular})
                        {
                            size_t n = pixels * (h == diffuse || h == specular ? 2 : 1);
                            if (front == RasterFrontLayer::Off)
                                reference.insert(reference.end(), data(h), data(h) + n);
                            else
                                CHECK_MSG(!std::memcmp(reference.data() + offset, data(h), n * 4),
                                          "Front replay changed output at word {}, frame {}, order {}", offset, frame, order);
                            offset += n;
                        }
                        if (front == RasterFrontLayer::Off) continue;
                        auto owner = data(owners), match = data(debug), z = data(depths), opaque = data(depth);
                        Array<uint32_t, tileCount> occupied{};
                        for (uint32_t p = 0; p < pixels; ++p)
                        {
                            CHECK_MSG(match[p] == (owner[p] ? 0xff00ff00u : 0xff000000u),
                                      "Front replay pixel {} owner {} color {}", p, owner[p], match[p]);
                            CHECK(owner[p] ? z[p] > opaque[p] : z[p] == opaque[p]);
                            occupied[(p / size.x / 8) * tileWidth + p % size.x / 8] |= uint32_t(owner[p] != 0);
                        }
                        CHECK(std::equal(occupied.begin(), occupied.end(), data(tiles)));
                        auto center = 32 * size.x + 162;
                        CHECK(!owner[center - 130] && data(pickID)[center - 130] == index[Blocker]);
                        CHECK(owner[center - 65] == index[Near] + 1);
                        CHECK(owner[center - 10] == index[frame == 1 ? Pane : Glass] + 1);
                        CHECK(owner[center + 10] == index[Pane] + 1);
                        CHECK(owner[center + 65] == index[Shell] + 1 && z[center + 65] == data(pickDepth)[center + 65]);
                        CHECK(owner[center + 130] == index[Rear] + 1 && data(pickID)[center + 130] == index[Unlit]);
                        auto value = [&](ResourceHandle h, uint32_t i)
                        {
                            return glm::unpackHalf1x16(r->DerefResource(h).Get<RHIBuffer*>()->Map<uint16_t>()[i]);
                        };
                        auto p = center - 10;
                        CHECK(value(base, 4*p) == .25f && value(base, 4*p+3) == .375f);
                        CHECK(value(normal, 4*p+2) == .25f && value(normal, 4*p+3) == (frame == 1 ? 0 : .625f));
                        CHECK(value(ior, 2*p) == 1.375f && value(ior, 2*p+1) == .5f);
                        CHECK(std::abs(value(normal, 4*(center-65))) < .001f &&
                              std::abs(value(normal, 4*(center-65)+1)) < .001f);
                    }
                    Examples_ResetRenderer(ctx);
                }
            }
        }
        Println("Front capture, tile occupancy, exact replay, motion and picking checks passed");
    }

    void CheckFrontLighting(ExampleVulkanContext& ctx, GPUScene& gpu, GeometryHandle plane)
    {
        constexpr RHIExtent2D size{33, 33};
        constexpr uint32_t count = size.x * size.y;
        constexpr int samples = 32;
        auto update = [&](int frame, bool stacked)
        {
            auto scene = gpu.BeginScene(stacked ? 3 : 2, stacked ? 3 : 2, 2);
            // The stacked test isolates direct (red), ambient (green) and unlit base color (blue).
            scene.lights[0] = {.flags = kGSLightTypeEnvironment, .color = kY, .power = stacked ? 1.f : 0.f};
            scene.lights[1] = {.flags = kGSLightTypeDirectional | to_integer(GSLightFlagsBits::UseShadow),
                               .color = stacked ? kX : float3(1), .power = 1, .direction = -kZ,
                               .params = {frame < samples ? .25f : 0.f, 0, 0, 0}};
            auto add = [&](uint32_t i, float z)
            {
                scene.instances[i] = {.transform = {0, 0, z}, .rotation = angleAxis(half_pi<float>(), kX),
                                      .scale = {3, 1, 3}, .materialIndex = i, .resourceIndex = plane.index};
            };
            add(0, -.75f);
            add(1, 0);
            scene.materials[0] = {.baseColorFactor = {0, 0, 0, 1}, .emissiveFactor = frame > samples ? kX : float3(0),
                                  .unlit = 1};
            scene.materials[1] = {.baseColorFactor = float4(.75f, .5f, .25f, 1), .roughnessFactor = .5f,
                                  .transmissionFactor = .5f, .ior = 1.5f};
            if (stacked)
            {
                add(2, frame == 2 ? .25f : -.25f);
                scene.materials[2] = {.baseColorFactor = float4(.5f), .roughnessFactor = .75f,
                                      .ior = 1.5f, .alphaMode = GSAlphaMode::Blended};
            }
            gpu.EndScene(scene, 0u);
        };
        double reference[2]{}, reconstructed[2]{};
        auto run = [&](bool full, bool stacked, bool rt, RasterBackLayer back = RasterBackLayer::FullForward,
                       RasterTransparency mode = RasterTransparency::AVBOIT, bool transmissionShadows = false)
        {
            bool const cheap = back != RasterBackLayer::FullForward;
            update(0, stacked);
            auto* r = ctx.renderer.get();
            RendererConfig cfg{.viewFlags = {}, .temporalReconstruction = !stacked || cheap,
                               .transparency = mode,
                               .frontLayer = full ? RasterFrontLayer::Full : RasterFrontLayer::Off,
                               .backLayer = back, .transmissionShadows = transmissionShadows,
                               .frontStatistics = true, .renderExtent = size};
            if (rt) cfg.viewFlags |= ViewFlagsBits::EnableRasterRTShadows;
            cfg.rasterDenoiser = RasterDenoiser::Raw;
            RendererUBO ubo{};
            RendererOutputs out;
            r->BeginSetup();
            auto resources = CreateGPUSceneRendererResources(r, &gpu);
            BuildGPUSceneUpdatePass(r, resources);
            BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
            ResourceHandle stats{}, direct[2]{}, final[2]{};
            if (full || cheap)
                stats = ReadOITBuffer(r, out.front.statistics, sizeof(RasterFrontStatistics));
            if (cheap && !full)
            {
                CHECK(out.front.depth != kInvalidHandle && out.front.instance == kInvalidHandle &&
                      out.front.primitive == kInvalidHandle);
                CHECK(out.front.tiles == kInvalidHandle && out.front.baseRoughness == kInvalidHandle &&
                      out.front.normalMetallicTransmission == kInvalidHandle && out.front.iorCoverage == kInvalidHandle &&
                      out.front.directDiffuse == kInvalidHandle && out.front.directSpecular == kInvalidHandle);
            }
            if (full)
            {
                direct[0] = Examples_ReadbackColor(r, out.front.directDiffuse, size, 8);
                direct[1] = Examples_ReadbackColor(r, out.front.directSpecular, size, 8);
            }
            if (!stacked || cheap)
            {
                final[0] = Examples_ReadbackColor(r, out.diffuse, size, 8);
                final[1] = Examples_ReadbackColor(r, out.specular, size, 8);
            }
            else
            {
                // Keep both composites live even when the harness reads only the counters.
                Examples_ReadbackColor(r, out.diffuse, size, out.aovFormat == RHIResourceFormat::R16G16B16A16SignedFloat ? 8 : 4);
            }
            r->EndSetup();
            FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1), .fovY = 2 * std::atan(.5f)};
            float blackDirect[2]{}, blackComposite{};
            for (int frame = 0; frame < (stacked ? 4 : samples + 2); ++frame)
            {
                if (stacked && frame == 2) update(frame, true);
                if (stacked && frame == 3) ++ubo.ptDenoiseHistoryEpoch;
                if (frame >= samples) update(frame, false);
                gpu.UpdateUBO(ubo);
                Examples_UpdateCameraUBO(ubo, r, camera, cfg);
                Examples_NewFrame(r);
                r->WaitForFrame();
                if (full || cheap)
                {
                    auto c = *r->DerefResource(stats).Get<RHIBuffer*>()->Map<RasterFrontStatistics>();
                    CHECK_MSG(c.produced == (full ? count : 0u) && c.matched == count && c.fallback == (stacked ? count : 0u),
                              "Front {} matched {} fallback {} produced {}", frame, c.matched, c.fallback, c.produced);
                    // Glass starts in front. From frame 2 the blended pane receives the front shadow.
                    bool glassFront = !stacked || frame < 2;
                    bool frontRT = rt && (!glassFront || transmissionShadows);
                    bool backRT = rt && stacked && !cheap && (glassFront || transmissionShadows);
                    CHECK_MSG(c.frontQueries == (frontRT ? count : 0u) && c.fallbackQueries == (backRT ? count : 0u),
                              "Front {} queries {} forward {}", frame, c.frontQueries, c.fallbackQueries);
                    if (!frame || frame >= samples || (stacked && frame >= 2)) CHECK(c.historyAccepted == 0);
                    if (frame == 1) CHECK(c.historyAccepted == (full ? count : 0u));
                }
                if (cheap)
                {
                    auto color = r->DerefResource(final[0]).Get<RHIBuffer*>()->Map<uint16_t>() + 4 * (count / 2);
                    CHECK(glm::unpackHalf1x16(color[0]) > 0 && glm::unpackHalf1x16(color[1]) > 0);
                    // The blended pane crosses the glass at frame 2. Both queues can be the rear surface.
                    float expected = back == RasterBackLayer::Unlit ? (frame < 2 ? .25f : .0625f) : 0;
                    CHECK_MSG(std::abs(glm::unpackHalf1x16(color[2]) - expected) < .002f,
                              "Back mode {} frame {} blue {} expected {}", uint32_t(back), frame,
                              glm::unpackHalf1x16(color[2]), expected);
                }
                if (stacked) continue;
                for (int lobe = 0; lobe < 2; ++lobe)
                {
                    auto output = r->DerefResource(final[lobe]).Get<RHIBuffer*>()->Map<uint16_t>();
                    auto signal = full ? r->DerefResource(direct[lobe]).Get<RHIBuffer*>()->Map<uint16_t>() : output;
                    if (frame < samples)
                    {
                        // A black background, unit coverage and no ambient isolate each direct lobe.
                        for (uint32_t i = 0; i < count; ++i)
                        {
                            float x = glm::unpackHalf1x16(signal[4*i]);
                            CHECK(std::isfinite(x) && x >= 0);
                            (full ? reconstructed : reference)[lobe] += x;
                            if (full)
                            {
                                float y = glm::unpackHalf1x16(output[4*i]);
                                CHECK_MSG(std::abs(x - y) < .002f, "Front lobe {} frame {} pixel {} direct {} output {}",
                                          lobe, frame, i, x, y);
                            }
                        }
                    }
                    else if (full)
                    {
                        float x = glm::unpackHalf1x16(signal[4*(count/2)]);
                        float y = glm::unpackHalf1x16(output[4*(count/2)]);
                        if (frame == samples)
                        {
                            blackDirect[lobe] = x;
                            if (!lobe) blackComposite = y;
                        }
                        else
                        {
                            CHECK(x > 0 && x == blackDirect[lobe]);
                            if (!lobe) CHECK(y > blackComposite + .2f);
                        }
                    }
                }
            }
            Examples_ResetRenderer(ctx);
        };
        bool rt = ctx.device->GetCapabilities().raytracingInline;
        run(false, false, rt);
        run(true, false, rt);
        run(true, true, false);
        if (rt)
        {
            run(true, true, true);
            run(true, true, true, RasterBackLayer::FullForward, RasterTransparency::AVBOIT, true);
            run(false, true, true, RasterBackLayer::Unlit, RasterTransparency::ForwardReference, true);
        }
        for (auto back : {RasterBackLayer::IndirectOnly, RasterBackLayer::Unlit})
        {
            run(false, true, rt, back);
            run(false, true, false, back, RasterTransparency::ForwardReference);
            run(true, true, rt, back);
        }
        Println("Back lighting, depth-only capture and rear shadow bypass checks passed");
        for (int lobe = 0; lobe < 2; ++lobe)
        {
            CHECK(reference[lobe] > 0 && std::abs(reconstructed[lobe] / reference[lobe] - 1) < .02);
            Println("Front lobe {} reference {} reconstructed {}", lobe, reference[lobe] / (samples * count),
                    reconstructed[lobe] / (samples * count));
        }
        Println("Front direct queries, fallback, history, refraction and lobe checks passed");
    }

    void CheckMaterialRouting(ExampleVulkanContext& ctx)
    {
        GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, {});
        GSMaterialStats materials;
        GSGeometryStats geometry;
        CHECK(gpu.QuerySceneMaterialStats(materials) == GPUScene::Result::InProgress);
        CHECK(gpu.QuerySceneGeometryStats(geometry) == GPUScene::Result::InProgress);
        CHECK(PTSceneSpecialization::For(gpu, RendererKind::Progressive).options == 0);
        auto texture = [&](uint8_t alpha)
        {
            FTexture image(GLOBAL_ALLOC);
            image.Initialize(RHIResourceFormat::R8G8B8A8Unorm, RHITextureDimension::E2D, 1, 1);
            image.bytes = {85, 255, 102, alpha};
            auto blobs = image.BlobReader();
            TextureHandle handle;
            CHECK(gpu.UploadMaterialTexture(blobs, SerializedFromTexture(image), handle, "Swatch", alpha == 255) ==
                  GPUScene::Result::InProgress);
            gpu.Join();
            return handle.index;
        };
        auto opaque = texture(255), mask = texture(102), hole = texture(0);
        auto mesh = Examples_MakePlaneMesh(1.5f);
        Array<FDynamicVertex, 4> vertices;
        for (size_t i = 0; i < vertices.size(); ++i)
            vertices[i] = FDynamicVertex::Pack(mesh.vertices[i]);
        GeometryHandle dynamic;
        CHECK(gpu.Allocate(4, 6, dynamic) == GPUScene::Result::Ready);
        gpu.BeginDynamicUpdate();
        gpu.UpdateDynamicMeshCPU(dynamic, vertices, mesh.lods[0].indices);
        gpu.EndDynamicUpdate();
        auto plane = Upload(gpu, std::move(mesh));
        Asset::Curve strand;
        strand.leaves.push_back({{0, -.7f, 0}, .5f, {0, .7f, 0}, .5f, 0, 1});
        strand.bounds = {{-.6f, -.7f, -.6f}, {.6f, .7f, .6f}};
        FSerializedCurve packed;
        Vector<unsigned char> bytes(GLOBAL_ALLOC);
        CHECK(Asset::PackCurve(strand, packed, bytes));
        FBlobDeserializer blobs(bytes);
        GeometryHandle curve;
        CHECK(gpu.Upload(&blobs, packed, curve) == GPUScene::Result::InProgress);
        gpu.Join();

        // A dim opaque backdrop makes transmission distinguishable from both opacity and emission.
        auto scene = gpu.BeginScene(10, 9, 1);
        scene.lights[0] = {.flags = kGSLightTypeEnvironment};
        for (uint32_t i = 0; i < 8; ++i)
        {
            scene.instances[i] = {.transform = {2.f * i - 6, 0, 0}, .rotation = angleAxis(half_pi<float>(), kX),
                                  .materialIndex = i, .resourceIndex = plane.index};
            scene.materials[i] = {.baseColorFactor = float4(1), .emissiveFactor = kX, .roughnessFactor = .5f};
        }
        auto m = scene.materials;
        m[0].baseColorTexture = opaque;
        m[0].alphaMode = GSAlphaMode::Blended;
        m[1].baseColorFactor.w = .25f;
        m[2].baseColorTexture = mask;
        m[2].alphaMode = GSAlphaMode::Blended;
        m[2].cullMode = GSCullMode::Front;
        scene.instances[2].rotation = angleAxis(-half_pi<float>(), kX);
        scene.instances[3] = {.materialIndex = 3, .resourceIndex = curve.index};
        m[3].transmissionFactor = m[3].ior = 1;
        m[3].baseColorFactor.x = .5f;
        m[3].emissiveFactor = float3(0);
        m[4].transmissionFactor = m[4].metallicFactor = 1;
        m[4].metallicRoughnessTexture = m[4].transmissionTexture = opaque;
        m[4].emissiveFactor = float3(0);
        scene.instances[5].resourceIndex = dynamic.index;
        m[5] = m[3];
        m[5].baseColorFactor.w = .8f;
        m[5].alphaMode = GSAlphaMode::Blended;
        m[6].metallicFactor = m[6].transmissionFactor = 1;
        scene.instances[7].transform = {0, 0, -.5f};
        scene.instances[7].scale = {16, 1, 2};
        m[7].emissiveFactor = .25f * kX;
        // A zero-alpha texel in front and a blended pane behind the opaque backdrop.
        scene.instances[8] = {.transform = {-1.8f, 0, .2f}, .rotation = angleAxis(half_pi<float>(), kX),
                              .materialIndex = 8, .resourceIndex = plane.index};
        m[8] = {.baseColorTexture = hole, .baseColorFactor = float4(1), .alphaMode = GSAlphaMode::Blended};
        scene.instances[9] = scene.instances[2];
        scene.instances[9].transform = {0, 0, -.9f};
        gpu.EndScene(scene, 0u);

        CHECK(gpu.QuerySceneMaterialStats(materials) == GPUScene::Result::Ready);
        CHECK(materials.materialCount == 9 && materials.referencedMaterialCount == 9);
        CHECK(materials.shaderBlockCounts[kMaterialShaderBlockPrincipled] == 9 && !materials.subsurfaceCount);
        CHECK(materials.transmissiveCount == 3 && materials.alphaTestedCount == 1 && materials.blendedCount == 3);
        CHECK(gpu.QuerySceneGeometryStats(geometry) == GPUScene::Result::Ready);
        CHECK(geometry.meshCount == 2 && geometry.dynamicMeshCount == 1 && geometry.curveCount == 1);
        CHECK(geometry.instanceCount == 10 && geometry.meshInstanceCount == 9 && geometry.curveInstanceCount == 1);
        CHECK(geometry.vertexCount == 36 && geometry.triangleCount == 18);
        CHECK(geometry.curveSegmentCount == 1 && geometry.curveEndpointCount == 2);
        auto strandCounts = gpu.GetInstancePrimitiveCounts(3);
        CHECK(strandCounts.curveSegmentCount == 1 && !strandCounts.triangleCount);
        CHECK(PTSceneSpecialization::For(gpu, RendererKind::Progressive).options ==
              to_integer(PTCompileOptionsBits::NoSubsurface));
        CHECK(PTSceneSpecialization::For(gpu, RendererKind::Realtime).options == 0);

        using enum GSInstanceFlagsBits;
        constexpr GSInstanceFlagsBits flags[]{Opaque, Alpha, Alpha | CullFront, Transmissive, Transmissive,
                                              Dynamic | Alpha | Transmissive, Opaque, Opaque, Alpha, Alpha | CullFront};
        using Q = RasterQueue;
        constexpr Q queues[]{Q::Opaque, Q::Opaque, Q::Transparency, Q::Transmission, Q::Transmission,
                             Q::Transmission, Q::Opaque, Q::Opaque, Q::Transparency, Q::Transparency};
        for (uint32_t i = 0; i < std::size(flags); ++i)
        {
            uint32_t kind = i == 3 ? kGSInstanceTypeCurve : kGSInstanceTypeMesh;
            CHECK(gpu.GetInstance(i).type == (to_integer(flags[i]) | kind));
            CHECK(gpu.GetInstance(i).rasterQueue == queues[i]);
        }
        CHECK(gpu.GetRasterQueueMask() == (RasterQueueBit(Q::Opaque) | RasterQueueBit(Q::Transparency) |
                                            RasterQueueBit(Q::Transmission)));

        auto check = [&](RasterTransparency mode, bool reduced = false, uint32_t filter = 0)
        {
            auto* r = ctx.renderer.get();
            bool picking = true;
            RendererConfig cfg{.viewFlags = {}, .temporalReconstruction = true, .transparency = mode,
                               .oitGridShading = reduced, .frontLayer = RasterFrontLayer::Capture,
                               .rasterDebugQueues = filter, .rasterPickActive = &picking,
                               .renderExtent = {7 * 64, 64}};
            if (filter) cfg.viewFlags = ViewFlagsBits::Meshlet;
            RendererUBO ubo{};
            RendererOutputs out;
            r->BeginSetup();
            auto resources = CreateGPUSceneRendererResources(r, &gpu);
            BuildGPUSceneUpdatePass(r, resources);
            // Exercise both the separate AOVs and the in-place FP16 resolve used by FSR.
            const bool combine = !filter && mode == RasterTransparency::AVBOIT;
            ResourceHandle sceneColor = kInvalidHandle;
            BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {}, combine ? &sceneColor : nullptr);
            CHECK((sceneColor != kInvalidHandle) == combine);
            auto result = Examples_ReadbackColor(r, out.diffuse, cfg.renderExtent, 8);
            auto spec = combine ? Examples_ReadbackColor(r, out.specular, cfg.renderExtent, 8) : kInvalidHandle;
            auto color = combine ? Examples_ReadbackColor(r, sceneColor, cfg.renderExtent, 8) : kInvalidHandle;
            CHECK((out.front.depth == kInvalidHandle) == bool(reduced || filter));
            CHECK(out.front.matches == kInvalidHandle);
            auto original = Examples_ReadbackRGBA8(r, out.instanceID, cfg.renderExtent);
            auto selection = filter ? original : Examples_ReadbackRGBA8(r, out.pickInstanceID, cfg.renderExtent);
            r->EndSetup();
            FExampleOrbitCamera camera{.radius = 2, .rot = quat(0, 0, 0, 1), .fovY = 2 * std::atan(.5f)};
            gpu.UpdateUBO(ubo);
            Examples_UpdateCameraUBO(ubo, r, camera, cfg);
            Examples_NewFrame(r);
            r->WaitForFrame();
            auto* ids = r->DerefResource(original).Get<RHIBuffer*>()->Map<uint32_t>();
            auto* picked = r->DerefResource(selection).Get<RHIBuffer*>()->Map<uint32_t>();
            auto center = [&](int column) { return 32 * cfg.renderExtent.x + 64 * column + 32; };
            if (filter)
            {
                CHECK(out.pickInstanceID == kInvalidHandle);
                bool alpha = filter & RasterQueueBit(Q::Transparency);
                bool glass = filter & RasterQueueBit(Q::Transmission);
                CHECK((ids[center(2)] == 8) == alpha);
                CHECK((ids[center(3)] == 3) == glass);
                CHECK((ids[center(5)] == 5) == glass);
                if (filter == RasterQueueBit(Q::Opaque)) CHECK(ids[center(2)] == 7 && ids[center(3)] == 7);
                if (filter == RasterQueueBit(Q::Transparency)) CHECK(ids[center(3)] == 9);
                Examples_ResetRenderer(ctx);
                return;
            }
            for (int i : {2, 3, 4, 5})
            {
                CHECK(ids[center(i)] == 7);
                CHECK_MSG(picked[center(i)] == i, "Expected to pick {}, got {}", i, picked[center(i)]);
            }
            CHECK(picked[center(6)] == 6);
            auto* pixels = r->DerefResource(result).Get<RHIBuffer*>()->Map<uint16_t>();
            if (combine)
            {
                auto* glossy = r->DerefResource(spec).Get<RHIBuffer*>()->Map<uint16_t>();
                auto* combined = r->DerefResource(color).Get<RHIBuffer*>()->Map<uint16_t>();
                for (uint32_t i = 0; i < cfg.renderExtent.x * cfg.renderExtent.y * 4; ++i)
                {
                    float expected = i % 4 == 3 ? 1.f : glm::unpackHalf1x16(pixels[i]) + glm::unpackHalf1x16(glossy[i]);
                    CHECK(std::abs(glm::unpackHalf1x16(combined[i]) - expected) <= std::max(expected / 1024, 6e-8f));
                }
            }
            constexpr float expected[]{1, .4375f, .55f, .125f, .03f, .15f, 1};
            for (uint32_t i = 0; i < std::size(expected); ++i)
            {
                float red = 0;
                for (uint32_t y = 20; y < 44; ++y)
                    for (uint32_t x = 20; x < 44; ++x)
                        red += glm::unpackHalf1x16(pixels[4 * (y * cfg.renderExtent.x + 64 * i + x)]);
                red /= 24 * 24;
                float tolerance = i == 1 ? .08f : i == 4 ? .015f : .002f;
                CHECK_MSG(std::abs(red - expected[i]) < tolerance,
                          "{} swatch {}: {} vs {}", kRasterTransparencyNames[uint32_t(mode) - 1], i, red, expected[i]);
            }
            Examples_ResetRenderer(ctx);
        };
        check(RasterTransparency::ForwardReference);
        check(RasterTransparency::AVBOIT);
        check(RasterTransparency::AVBOIT, true);
        for (auto filter : {RasterQueueBit(Q::Opaque), RasterQueueBit(Q::Transparency),
                            RasterQueueBit(Q::Transmission), RasterQueueBit(Q::Transparency) | RasterQueueBit(Q::Transmission)})
            check(RasterTransparency::ForwardReference, false, filter);
        Println("Raster queue filtering, picking and coverage checks passed");
        CheckAlphaModes(ctx, gpu, plane, opaque, mask);
        CheckFrontLayer(ctx, gpu, plane, hole);
        CheckFrontLighting(ctx, gpu, plane);
        CheckBlendedProbes(ctx, gpu, plane);

        // Uploaded curves and unused material rows must not pin the full shader.
        auto publish = [&](GeometryHandle handle, uint32_t slot)
        {
            auto t = gpu.BeginScene(1, 2, 1);
            t.lights[0] = {.flags = kGSLightTypeEnvironment};
            t.materials[0] = {.baseColorFactor = float4(1), .subsurfaceFactor = 1,
                              .shaderBlockID = kMaterialShaderBlockHair};
            t.materials[1] = {.baseColorFactor = float4(1), .subsurfaceFactor = 1};
            t.instances[0] = {.materialIndex = slot, .resourceIndex = handle.index};
            gpu.EndScene(t, 0u);
        };
        publish(plane, 0);
        CHECK(gpu.QuerySceneMaterialStats(materials) == GPUScene::Result::Ready);
        CHECK(materials.materialCount == 2 && materials.referencedMaterialCount == 1 && !materials.subsurfaceCount);
        CHECK(materials.shaderBlockCounts[kMaterialShaderBlockHair] == 1);
        auto progressive = PTSceneSpecialization::For(gpu, RendererKind::Progressive);
        auto realtime = PTSceneSpecialization::For(gpu, RendererKind::Realtime);
        publish(plane, 1);
        CHECK(progressive.RequiresRebuild(gpu, RendererKind::Progressive));
        CHECK(!realtime.RequiresRebuild(gpu, RendererKind::Realtime));
        publish(curve, 0);
        CHECK(progressive.RequiresRebuild(gpu, RendererKind::Progressive));
        CHECK(realtime.RequiresRebuild(gpu, RendererKind::Realtime));
        auto empty = gpu.BeginScene(0, 0, 1);
        CHECK(gpu.QuerySceneGeometryStats(geometry) == GPUScene::Result::Ready && geometry.curveCount == 1);
        empty.lights[0] = {.flags = kGSLightTypeEnvironment};
        gpu.EndScene(empty, 0u);
        CHECK(gpu.QuerySceneGeometryStats(geometry) == GPUScene::Result::Ready && !geometry.instanceCount);
        CHECK(gpu.QuerySceneMaterialStats(materials) == GPUScene::Result::Ready && !materials.materialCount);
        CHECK(!progressive.RequiresRebuild(gpu, RendererKind::Progressive));
        CHECK(!realtime.RequiresRebuild(gpu, RendererKind::Realtime));
        Println("GPUScene statistics and path tracing specialization checks passed");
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
        TextureHandle density{};

        void Submit(GPUScene& gpu, Settings const& s, bool shadows)
        {
            auto scene = gpu.BeginScene(s.layers + 1, s.layers + 1, 3, true, density.IsValid() ? 2u : 0u);
            if (density.IsValid())
            {
                for (uint32_t i = 0; i < 2; ++i)
                {
                    float z = i ? .65f : -1.35f;
                    scene.volumes[i] = {{-4, -4, z}, .38f, {4, 4, z + .7f}, 1, {.61f, .76f, 1}, 0};
                    scene.volumes[i].densityTexture = density.index;
                }
            }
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
                                       .transmissionFactor = s.transmission,
                                       .ior = 1.5f,
                                       .specularFactor = 1,
                                       .specularColorFactor = float3(1),
                                       .alphaMode = s.Additive(id) ? GSAlphaMode::Additive : s.alphaMode,
                                       .unlit = s.unlit};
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
            Examples_BeginControls(input, 16, std::max(16, height - 16 - 11 * 18));
            Examples_PushScale(input, 1);
            Examples_PushColor(input, 104, 244, 203);
            Examples_Text(
                input,
                Format("Transparency  |  {} {}  |  {:.0f} FPS", s.layers, s.layers == 1 ? "layer" : "layers", rate));
            Examples_PopColor(input);
            if (IsRaster(s.mode) && s.transmission > 0)
                Examples_Text(input, "Screen-space transmission");
            else if (IsRaster(s.mode) && Examples_Button(input, s.alphaMode == GSAlphaMode::Stochastic ?
                         "Stochastic" : kRasterTransparencyNames[uint32_t(cfg.transparency) - 1]))
            {
                if (s.alphaMode == GSAlphaMode::Stochastic)
                {
                    s.alphaMode = GSAlphaMode::Blended;
                    cfg.transparency = RasterTransparency::ForwardReference;
                }
                else if (cfg.transparency == RasterTransparency::ForwardReference)
                    cfg.transparency = RasterTransparency::AVBOIT;
                else
                    s.alphaMode = GSAlphaMode::Stochastic;
                input.wantResizeOrRebuild = true;
            }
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

    struct Reference
    {
        RasterTransparencyCapture capture{2u * 1024 * 1024};
        ResourceHandle list{}, bgD{}, bgS{}, outD{}, outS{}, attenuation{};

        void Read(Renderer* r, RendererOutputs const& out)
        {
            CHECK(out.aovFormat == RHIResourceFormat::R16G16B16A16SignedFloat);
            bgD = Examples_ReadbackColor(r, capture.backgroundDiffuse, out.extent, 8);
            bgS = Examples_ReadbackColor(r, capture.backgroundSpecular, out.extent, 8);
            outD = Examples_ReadbackColor(r, out.diffuse, out.extent, 8);
            outS = Examples_ReadbackColor(r, out.specular, out.extent, 8);
            attenuation = Examples_ReadbackColor(r, capture.attenuation, out.extent, 8);
            list = ReadOITBuffer(r, capture.fragments, capture.Bytes());
        }

        void Check(Renderer* r, RendererConfig const& cfg, Settings const& settings) const
        {
            struct Fragment
            {
                uint32_t pixel;
                float depth;
                uint32_t layer, triangle;
                float4 rgba;
            };
            static_assert(sizeof(Fragment) == 32);
            auto* words = r->DerefResource(list).Get<RHIBuffer*>()->Map<uint32_t>();
            uint32_t count = words[0];
            CHECK_MSG(count <= capture.capacity, "OIT reference overflow: {} fragments", count);
            bool const blended = settings.alpha < 1 || settings.transmission > 0 || settings.Additive(0);
            CHECK((count > 0) == (blended && settings.alpha > 0));
            float const opacity = settings.alpha;
            Vector<Fragment> sorted(GLOBAL_ALLOC);
            sorted.resize(count);
            if (count)
                std::memcpy(sorted.data(), words + 4, count * sizeof(Fragment));
            uint32_t pixels = cfg.renderExtent.x * cfg.renderExtent.y;
            for (auto const& f : sorted)
            {
                CHECK(f.pixel < pixels && f.depth > 0 && std::isfinite(f.depth) && f.layer < settings.layers);
                bool add = settings.transmission == 0 && settings.Additive(f.layer);
                CHECK(std::abs(f.rgba.w - (add ? -opacity : opacity)) < 1e-6f);
                if (settings.unlit && !settings.transmission && (!cfg.froxel.enabled || add))
                {
                    float t = settings.layers == 1 ? .5f : float(f.layer) / (settings.layers - 1);
                    float3 base = Spectrum(settings.shape == Shape::Shells ? std::sqrt(t) : t);
                    // Fog can attenuate additive light, but must not add in-scattering again.
                    float tr = cfg.froxel.enabled ? dot(float3(f.rgba), base) / dot(base, base) : 1.f;
                    CHECK(tr >= 0 && tr <= 1.00001f && length(float3(f.rgba) - tr * base) < 1e-5f);
                }
            }
            std::sort(sorted.begin(), sorted.end(),
                      [](Fragment const& a, Fragment const& b)
                      {
                          if (a.pixel != b.pixel)
                              return a.pixel < b.pixel;
                          if (a.depth != b.depth)
                              return a.depth > b.depth;
                          if (a.layer != b.layer)
                              return a.layer < b.layer;
                          return a.triangle < b.triangle;
                      });
            auto map = [&](ResourceHandle h) { return r->DerefResource(h).Get<RHIBuffer*>()->Map<uint16_t>(); };
            auto* bd = map(bgD);
            auto* bs = map(bgS);
            auto* od = map(outD);
            auto* os = map(outS);
            auto* att = map(attenuation);
            bool av = capture.grid;
            double squared = 0, maxT = 0;
            size_t cursor = 0;
            for (uint32_t pixel = 0; pixel < pixels; ++pixel)
            {
                auto rgb = [pixel](uint16_t const* data)
                {
                    auto p = data + 4 * pixel;
                    return glm::dvec3(glm::unpackHalf1x16(p[0]), glm::unpackHalf1x16(p[1]), glm::unpackHalf1x16(p[2]));
                };
                glm::dvec3 ref = rgb(bd) + rgb(bs);
                double tr = 1;
                while (cursor < count && sorted[cursor].pixel == pixel)
                {
                    float4 rgba = sorted[cursor++].rgba;
                    double visibility = 1. - std::max(0.f, rgba.w);
                    ref = std::abs(double(rgba.w)) * glm::dvec3(rgba) + visibility * ref;
                    tr *= visibility;
                }
                auto err = ref - rgb(od) - rgb(os);
                squared += glm::dot(err, err);
                double a = glm::unpackHalf1x16(att[4 * pixel + 3]);
                double actual = av ? std::exp(-a) : 1. - a;
                CHECK(std::isfinite(actual));
                maxT = std::max(maxT, std::abs(actual - tr));
            }
            double rmse = std::sqrt(squared / (3. * pixels));
            Println("OIT reference {} fragments, linear RGB RMSE {}, max T error {}", count, rmse, maxT);
            CHECK(std::isfinite(rmse) && maxT < .015);
            if (settings.shape == Shape::Panes && (!av || settings.layers == 1))
                CHECK(rmse < .005);
        }
    };

    ResourceHandle Setup(Renderer* r, GPUScene& gpu, Settings const& s, RendererConfig& cfg, RendererUBO& ubo,
                         TAAConfig const& taa, ExampleInputState const& input, bool capture, Reference& reference)
    {
        r->BeginSetup();
        if (!capture)
            cfg.renderExtent = Examples_RenderExtent(r->GetSwapchainExtent());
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
        if (cfg.oitCapture)
            reference.Read(r, out);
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
    String shape, order, mode;
    args("scene", "panes") >> shape;
    args("order", "forward") >> order;
    args("mode", "raster") >> mode;
    args("layers", s.layers) >> s.layers;
    args("alpha", s.alpha) >> s.alpha;
    args("transmission", s.transmission) >> s.transmission;
    s.additive = args["additive"];
    s.mixedAdditive = args["mixed-additive"];
    s.unlit = args["unlit"];
    CHECK(!(s.additive && s.mixedAdditive));
    bool test = args["test-oit"];
    s.accumulate = !test && !args["single"];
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
    CHECK(s.transmission >= 0 && s.transmission <= 1);

    auto path = args.params().find("capture");
    bool capture = test || path != args.params().end();
    uint32_t frames{};
    args("frames", capture ? (s.accumulate ? 96 : 1) : 0) >> frames;
    CHECK(!capture || frames > 0);
    SDL_Window* window = capture
        ? nullptr
        : SDL_CreateWindow(FOUNDATION_APPLICATION_TITLE("Transparency"), 1280, 720, Examples_SDLWindowFlagsVulkan);
    CHECK(capture || window);
    auto ctx = Examples_InitVulkan(window, argc, argv);
    bool hasRT = ctx.device->GetCapabilities().raytracingInline;
    CHECK(hasRT || IsRaster(s.mode));
    if (test)
        CheckMaterialRouting(ctx);
    if (test && hasRT)
        CheckPathTracerCulling(ctx);
    GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, {});
    Sculpture sculpture{Upload(gpu, MakeStrip(false)), Upload(gpu, MakeStrip(true)),
                        Upload(gpu, Examples_MakeSphereMesh(1, 80, 40))};
    FTexture density(GLOBAL_ALLOC);
    if (args["fog"])
    {
        density.Initialize(RHIResourceFormat::R8Unorm, RHITextureDimension::E3D, 2, 2, 2);
        density.bytes.resize(density.GetSize());
        std::memset(density.bytes.data(), 255, density.bytes.size());
        auto* pool = gpu.GetTexture3DPool();
        pool->Reserve(uint32_t(pool->GetStats().activeBindings + 1));
        CHECK(gpu.Upload(density, sculpture.density, "Uniform density", true) == GPUScene::Result::Ready);
    }
    gpu.Join();

    RendererConfig cfg{.viewFlags = {}, .cullFlags = CullFlagsBits::Frustum};
    String transparency;
    Reference reference;
    args("transparency", test || s.additive || s.mixedAdditive ? "forward" : "stochastic") >> transparency;
    s.alphaMode = transparency == "stochastic" ? GSAlphaMode::Stochastic : GSAlphaMode::Blended;
    if (transparency == "forward")
        cfg.transparency = RasterTransparency::ForwardReference;
    else if (transparency == "avboit")
        cfg.transparency = RasterTransparency::AVBOIT;
    else
        CHECK(transparency == "stochastic");
    args("width", test ? 321u : 1280u) >> cfg.renderExtent.x;
    args("height", test ? 181u : 720u) >> cfg.renderExtent.y;
    CHECK(cfg.renderExtent.x >= 16 && cfg.renderExtent.y >= 16 && cfg.renderExtent.x <= 8192 &&
          cfg.renderExtent.y <= 8192);
    args("oit-tile", 8u) >> cfg.oitTileSize;
    args("oit-slices", 128u) >> cfg.oitSlices;
    args("oit-range", 128.f) >> cfg.oitRange;
    args("oit-view", 0u) >> cfg.oitView;
    String back;
    args("back-lighting", "forward") >> back;
    if (back == "indirect") cfg.backLayer = RasterBackLayer::IndirectOnly;
    else if (back == "unlit") cfg.backLayer = RasterBackLayer::Unlit;
    else CHECK_MSG(back == "forward", "--back-lighting expects forward, indirect or unlit");
    if (cfg.backLayer != RasterBackLayer::FullForward)
    {
        CHECK_MSG(!test && IsRaster(s.mode) && !args["oit-grid-shading"] && !args["front-match"] && !args["front-capture"],
                  "Back lighting requires full-resolution raster without capture diagnostics");
    }
    if (args["front-full"] || args["front-match"] || args["front-capture"])
    {
        CHECK_MSG(!test && IsRaster(s.mode) && !args["oit-grid-shading"],
                  "Front layers require full-resolution raster without the fragment-list reference");
        cfg.frontLayer = args["front-full"] ? RasterFrontLayer::Full :
                         args["front-match"] ? RasterFrontLayer::Match : RasterFrontLayer::Capture;
    }
    cfg.oitAdaptive = !args["fixed"];
    cfg.oitGridShading = args["oit-grid-shading"];
    if (test)
    {
        CHECK_MSG(!cfg.oitGridShading, "--test-oit requires full-resolution fragment capture");
        CHECK(IsRaster(s.mode) && (s.alphaMode == GSAlphaMode::Blended || s.transmission > 0) && cfg.oitView == 0);
        cfg.temporalReconstruction = true; // FP16 AOVs without TAA
        cfg.oitCapture = &reference.capture;
    }
    cfg.froxel.enabled = args["fog"];
    cfg.froxel.range = 18;
    cfg.froxel.slices = 128;
    if (hasRT && args["ray-shadows"])
        cfg.viewFlags |= ViewFlagsBits::EnableRasterRTShadows;
    cfg.transmissionShadows = args["transmission-shadows"];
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
        {
            auto queues = gpu.GetRasterQueueMask();
            auto eligible = gpu.GetRasterFrontQueues();
            bool additive = gpu.HasRasterAdditive();
            sculpture.Submit(gpu, s, cfg.viewFlags & ViewFlagsBits::EnableRasterRTShadows);
            input.wantResizeOrRebuild |= queues != gpu.GetRasterQueueMask() || additive != gpu.HasRasterAdditive() ||
                                         (cfg.UsesFrontLayer() && eligible != gpu.GetRasterFrontQueues());
        }
        if (window)
            hud.DrawOrder(input, gpu, int(ctx.renderer->GetSwapchainExtent().x));
        if (input.wantResizeOrRebuild)
        {
            if (window)
                Examples_ResetRenderer(ctx);
            readback = Setup(ctx.renderer.get(), gpu, s, cfg, ubo, taa, input, capture, reference);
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
                if (test)
                    reference.Check(r, cfg, s);
                if (path == args.params().end())
                    break;
                auto* pixels = r->DerefResource(readback).Get<RHIBuffer*>()->Map<unsigned char>();
                CHECK(stbi_write_png(path->second.c_str(), cfg.renderExtent.x, cfg.renderExtent.y, 4, pixels, 0));
            }
            break;
        }
    }
    Examples_DestroyVulkan(window, ctx);
    return 0;
}
