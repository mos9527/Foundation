// Demonstrates CPU branch bending, GPU leaf flutter and instanced foliage with an adjustable shutter.
#include "Examples.hpp"
#include "Shaders/DynamicFoliage.h"
#include <Renderer/GPUScene.hpp>
#include <algorithm>
#include <argh.h>
#include <glm/gtc/packing.hpp>
#include <cmath>
#include <random>

namespace
{
    // Each limb is a tapered tube. A child starts on a ring of its parent, so
    // sampling one wind field at the ring centers keeps every fork connected.
    constexpr uint32_t kSpans = 9;
    constexpr uint32_t kSides = 8;
    constexpr float kGoldenAngle = 2.3999632f;
    constexpr float3 kUp{0, 1, 0};

    struct Ring
    {
        float3 center;
        float radius;
    };

    struct Shoot
    {
        uint32_t limb, ring;
        quat localRotation;
        GSInstance instance;
    };

    struct Tree
    {
        Vector<Array<Ring, kSpans + 1>> limbs{GLOBAL_ALLOC};
        Vector<Shoot> shoots{GLOBAL_ALLOC};
        Vector<FDynamicVertex> bark{GLOBAL_ALLOC};
        Vector<uint32_t> indices{GLOBAL_ALLOC};

        Tree()
        {
            std::minstd_rand rng{4711};
            Grow(rng, 0, float3(0), kUp, 4.25f, 0.18f);
            bark.resize(limbs.size() * (kSpans + 1) * kSides);
            for (uint32_t limb = 0; limb < limbs.size(); ++limb)
            {
                for (uint32_t ring = 0; ring < kSpans; ++ring)
                {
                    uint32_t first = (limb * (kSpans + 1) + ring) * kSides;
                    for (uint32_t side = 0; side < kSides; ++side)
                    {
                        uint32_t a = first + side, b = first + (side + 1) % kSides;
                        indices.insert(indices.end(), {a, a + kSides, b, b, a + kSides, b + kSides});
                    }
                }
            }
        }

        void Pose(float time, float strength)
        {
            Array<float3, kSides> radial;
            for (uint32_t side = 0; side < kSides; ++side)
            {
                float angle = two_pi<float>() * side / kSides;
                radial[side] = float3(std::cos(angle), 0, std::sin(angle));
            }
            size_t nextShoot = 0;
            for (uint32_t limb = 0; limb < limbs.size(); ++limb)
            {
                auto const& rings = limbs[limb];
                Array<float3, kSpans + 1> centers;
                for (uint32_t i = 0; i <= kSpans; ++i)
                {
                    float3 p = rings[i].center;
                    float phase = 2.7f * time - 0.8f * p.x - 0.55f * p.y;
                    float gust = std::sin(phase) + 0.35f * std::sin(1.9f * phase + p.z);
                    centers[i] = p +
                        strength * p.y * p.y * 0.036f *
                            float3(gust, -0.08f * gust * gust, 0.24f * std::sin(phase + p.z));
                }
                for (uint32_t i = 0; i <= kSpans; ++i)
                {
                    uint32_t lo = i ? i - 1 : 0, hi = std::min(i + 1, kSpans);
                    float3 span = centers[hi] - centers[lo];
                    float spanLength = length(span);
                    float3 axis = limb == 0 && i == 0 ? kUp : span / spanLength;
                    float taper = (rings[lo].radius - rings[hi].radius) / spanLength;
                    quat frame(kUp, axis);
                    for (uint32_t side = 0; side < kSides; ++side)
                    {
                        float3 outward = frame * radial[side];
                        bark[(limb * (kSpans + 1) + i) * kSides + side] =
                            FDynamicVertex::Pack({.position = centers[i] + outward * rings[i].radius,
                                            .normal = normalize(outward + taper * axis),
                                            .tangent = cross(outward, axis),
                                            .bitangentSign = -1.0f,
                                            .uv = {float(side) / kSides, float(i) / kSpans}});
                    }
                    // Shoots are generated in limb/ring order. Their bases and rotations
                    // follow the very same frames that place the bark vertices.
                    while (nextShoot < shoots.size() && shoots[nextShoot].limb == limb && shoots[nextShoot].ring == i)
                    {
                        auto& shoot = shoots[nextShoot++];
                        shoot.instance.transform = centers[i];
                        shoot.instance.rotation = frame * shoot.localRotation;
                    }
                }
            }
        }

    private:
        void Grow(std::minstd_rand& rng, uint32_t depth, float3 base, float3 axis, float length, float radius)
        {
            auto random = [&] { return std::generate_canonical<float, 24>(rng); };
            uint32_t limb = static_cast<uint32_t>(limbs.size());
            Array<Ring, kSpans + 1> rings;
            float azimuth = two_pi<float>() * random();
            float3 sweep{std::cos(azimuth), 0, std::sin(azimuth)};
            float3 center = base;
            for (uint32_t i = 0; i <= kSpans; ++i)
            {
                float u = float(i) / kSpans;
                rings[i] = {center, radius * (1.0f - 0.96f * u)};
                center += normalize(axis + u * (0.38f * sweep + 0.48f * kUp)) * (length / kSpans);
            }
            if (depth == 0)
                rings[0].radius *= 1.65f;
            limbs.push_back(rings);

            // Mature wood carries lateral limbs. Fine twigs carry alternating sprays of leaves.
            for (uint32_t i = 1; i <= kSpans; ++i)
            {
                if ((depth == 3 && (i % 2 == 0 || i == kSpans)) || (depth == 2 && i == kSpans))
                {
                    float roll = azimuth + i * kGoldenAngle;
                    quat orientation = angleAxis(roll, kUp) * angleAxis(0.55f + 0.65f * random(), float3(0, 0, 1)) *
                        angleAxis(2.0f * random() - 1.0f, kUp);
                    shoots.push_back({limb, i, orientation,
                                      GSInstance{.scale = float3(0.78f + 0.48f * random()),
                                                 .materialIndex = 2u + static_cast<uint32_t>(rng() % 3u)}});
                }
            }
            if (depth == 3)
                return;
            uint32_t first = depth == 2 ? 4u : 3u;
            uint32_t stride = depth == 0 ? 1u : 2u;
            for (uint32_t i = first; i <= kSpans; i += stride)
            {
                float u = float(i) / kSpans;
                float angle = azimuth + kGoldenAngle * ((i - first) / stride) + 0.4f * random();
                float3 lateral{std::cos(angle), 0, std::sin(angle)};
                float3 tangent = normalize(rings[i].center - rings[i - 1].center);
                float3 direction =
                    normalize(quat(kUp, tangent) * lateral + (0.4f + 0.6f * random()) * tangent + 0.18f * kUp);
                float childLength = length * (0.74f - 0.32f * u) * (0.88f + 0.24f * random());
                Grow(rng, depth + 1, rings[i].center, direction, childLength, radius * (0.54f - 0.24f * u));
            }
        }
    };

    struct FoliageUpdate
    {
        GeometryHandle mesh;
        float time{};
        float strength{1.0f};
        bool writeIndices{true};
        bool dirty{};
    };

    void UpdateTree(GPUScene& gpu, Tree& tree, GeometryHandle bark, FoliageUpdate const& foliage)
    {
        tree.Pose(foliage.time, foliage.strength);
        gpu.BeginDynamicUpdate();
        gpu.UpdateDynamicMeshCPU(bark, tree.bark,
                                 foliage.writeIndices ? Span<const uint32_t>(tree.indices)
                                                      : Span<const uint32_t>{});
        gpu.UpdateDynamicMeshGPU(foliage.mesh, true, foliage.writeIndices);
        gpu.EndDynamicUpdate();
    }

    void BuildFoliagePass(Renderer* renderer, RendererResources const& resources, FoliageUpdate const& foliage)
    {
        renderer->CreatePass(
            "Wind in foliage", RHIDeviceQueueType::Compute, 0u,
            [=](PassHandle pass, Renderer* r)
            {
                r->BindShader(pass, RHIShaderStageBits::Compute, "main",
                              r->GetApplication()->ResolveRelativePathBase("Data/Shaders/DynamicFoliage.spv"));
                r->BindBufferUnordered(pass, resources.dynamicPrimitiveBuffer, RHIPipelineStageBits::ComputeShader,
                                       "dynamicPrimitives");
                r->BindPushConstant(pass, RHIShaderStageBits::Compute, 0, sizeof(FoliagePush));
            },
            [resources, &foliage](PassHandle pass, Renderer* r, RHICommandList* cmd)
            {
                if (!foliage.dirty)
                    return;
                uint32_t offset, type;
                GSInstanceFlags flags;
                resources.scene->ResolveGeometry(foliage.mesh, offset, type, flags);
                FoliagePush push{offset, uint32_t(foliage.writeIndices), foliage.time, foliage.strength};
                r->CmdSetPipeline(pass, cmd);
                r->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, 0, push);
                r->CmdDispatch(pass, cmd, {kFoliageFaces, 1, 1});
            });
    }

    void CommitTree(GPUScene& gpu, Tree const& tree, GeometryHandle ground, GeometryHandle bark,
                    GeometryHandle foliage, RendererUBO& ubo, bool holdExposure)
    {
        auto tables = gpu.BeginScene(2 + static_cast<uint32_t>(tree.shoots.size()), 5, 2, true);
        tables.instances[0] = GSInstance{.materialIndex = 0, .resourceIndex = ground.index};
        tables.instances[1] = GSInstance{.materialIndex = 1, .resourceIndex = bark.index};
        for (uint32_t i = 0; i < tree.shoots.size(); ++i)
        {
            tables.instances[2 + i] = tree.shoots[i].instance;
            tables.instances[2 + i].resourceIndex = foliage.index;
        }
        // Generation order is fixed for the lifetime of the tree.
        for (uint32_t i = 0; i < tables.instances.size(); ++i)
            tables.instanceMotionIDs[i] = i;

        constexpr float3 colors[] = {{0.24f, 0.22f, 0.15f},
                                     {0.21f, 0.093f, 0.041f},
                                     {0.11f, 0.30f, 0.034f},
                                     {0.23f, 0.41f, 0.049f},
                                     {0.36f, 0.49f, 0.071f}};
        for (uint32_t i = 0; i < tables.materials.size(); ++i)
            tables.materials[i] =
                GSMaterial{.baseColorFactor = float4(colors[i], 1), .roughnessFactor = 0.85f, .ior = 1.5f};
        tables.lights[0] = GSLight{.flags = kGSLightTypeEnvironment, .color = {0.58f, 0.73f, 0.92f}, .power = 0.8f};
        tables.lights[1] = GSLight{.flags = kGSLightTypeDirectional | to_integer(GSLightFlagsBits::UseShadow),
                                   .color = {1.0f, 0.89f, 0.68f},
                                   .power = 3.0f,
                                   .direction = normalize(float3(0.7f, -1.0f, -0.5f)),
                                   .params = float4(0.035f, 0, 0, 0)};
        GPUSceneUpdateFlags flags = kDefaultGPUSceneUpdateFlags;
        if (holdExposure)
            flags |= GPUSceneUpdateFlagsBits::HoldMotionHistory;
        gpu.EndScene(tables, flags);
        gpu.UpdateUBO(ubo);
    }

    void RebuildGraph(ExampleVulkanContext& ctx, RendererUBO& ubo, GPUScene& gpu, RendererConfig& cfg,
                      ExampleInputState& input, FoliageUpdate const& foliage, ExampleRenderer renderer,
                      ExampleMotionBlur const& blur)
    {
        Examples_ResetRenderer(ctx, RendererDesc{});
        ctx.renderer->BeginSetup();
        cfg.renderExtent = Examples_RenderExtent(ctx.renderer->GetSwapchainExtent());
        auto resources = CreateGPUSceneRendererResources(ctx.renderer.get(), &gpu);
        BuildGPUSceneUpdatePass(ctx.renderer.get(), resources); // Capture history, then upload the CPU bark.
        BuildFoliagePass(ctx.renderer.get(), resources, foliage);
        RendererOutputs outputs{};
        Example_BuildExampleRenderer(renderer, ctx.renderer.get(), &ubo, resources, cfg, outputs);
        Examples_BuildMotionBlur(ctx.renderer.get(), resources, outputs, &blur);
        Examples_BuildTonemappingPass(ctx.renderer.get(), &ubo, outputs, true);
        RenderUtils::createCSDebugTextPassBackBuffer(ctx.renderer.get(), "Debug Text", Examples_HudLines(input));
        ctx.renderer->EndSetup();
    }
} // namespace

int main(int argc, char** argv)
{
    bool const test = argh::parser(argc, argv)["test"];
    SDL_Window* window = test ? nullptr
                              : SDL_CreateWindow(FOUNDATION_APPLICATION_TITLE("Dynamic Geometry - Wind Tree"),
                                                 1280, 720, Examples_SDLWindowFlagsVulkan);
    auto ctx = Examples_InitVulkan(window, argc, argv, RendererDesc{});

    GPUSceneDesc desc{};
    desc.primitivePageSize = 64u * 1024u;
    desc.dynamicGeometryPageSize = 256u * 1024u;
    desc.uploadPageSize = 256u * 1024u;
    desc.geometryReserve = 8;
    GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, desc);
    GeometryHandle ground{}, bark{};
    FoliageUpdate foliage{};
    Tree tree;
    {
        FImportedMesh plane = Examples_MakePlaneMesh(160.0f);
        plane.Optimize();
        plane.ClusterizeDAG();
        plane.Quantize();
        CHECK(gpu.Upload(plane, ground) == GPUScene::Result::Ready);
        constexpr auto history = GPUScene::GeometryHistory::KeepPositionHistory;
        CHECK(gpu.Allocate(static_cast<uint32_t>(tree.bark.size()), static_cast<uint32_t>(tree.indices.size()), bark,
                           false, history) == GPUScene::Result::Ready);
        CHECK(gpu.Allocate(kFoliageFaces * kVerticesPerFace, kFoliageFaces * kIndicesPerFace, foliage.mesh, true,
                           history) == GPUScene::Result::Ready);
    }

    RendererUBO ubo{};
    ubo.ptMaxBounces = 2u;
    RendererConfig cfg{.cullFlags{CullFlagsBits::Frustum | CullFlagsBits::Backface}};
    bool const raytracing = ctx.device->GetCapabilities().raytracingInline;
    if (!raytracing)
        cfg.viewFlags &= ~to_integer(ViewFlagsBits::EnableRasterRTShadows);
    ExampleRenderer renderer = ExampleRenderer::Raster;
    FExampleOrbitCamera camera{.center = {-0.7f, 3.42f, 0.0f},
                               .radius = 11.3f,
                               .rot = angleAxis(radians(-10.0f), float3(1, 0, 0)),
                               .zNear = 0.02f,
                               .fovY = radians(42.0f)};
    if (test)
    {
        // Re-upload an unchanged pose, then deform both streams. Check the history
        // snapshot and the current GPU-authored leaf and CPU-authored bark geometry.
        auto* r = ctx.renderer.get();
        cfg.renderExtent = {320, 256};
        ResourceHandle ids, motion;
        for (int step = 0; step < 3; ++step)
        {
            foliage.dirty = true;
            foliage.writeIndices = step == 0;
            foliage.time = step == 2 ? .1f : 0.f;
            UpdateTree(gpu, tree, bark, foliage);
            CommitTree(gpu, tree, ground, bark, foliage.mesh, ubo, false);
            if (!step)
            {
                r->BeginSetup();
                auto resources = CreateGPUSceneRendererResources(r, &gpu);
                BuildGPUSceneUpdatePass(r, resources);
                BuildFoliagePass(r, resources, foliage);
                RendererOutputs out;
                Example_BuildExampleRenderer(renderer, r, &ubo, resources, cfg, out);
                ids = Examples_ReadbackColor(r, out.instanceID, cfg.renderExtent, 4);
                motion = Examples_ReadbackColor(r, BuildGeometryMotionVectors(r, resources, out), cfg.renderExtent, 4);
                r->EndSetup();
            }
            Examples_UpdateCameraUBO(ubo, r, camera, cfg);
            Examples_NewFrame(r);
            r->WaitForFrame();
            auto* instance = r->DerefResource(ids).Get<RHIBuffer*>()->Map<uint32_t>();
            auto* velocity = r->DerefResource(motion).Get<RHIBuffer*>()->Map<uint32_t>();
            uint32_t visible[2]{}, moving[2]{};
            for (uint32_t i = 0; i < cfg.renderExtent.x * cfg.renderExtent.y; ++i)
            {
                if (!instance[i] || instance[i] >= tree.shoots.size() + 2) continue;
                int kind = instance[i] == 1 ? 0 : 1;
                float speed = length(glm::unpackHalf2x16(velocity[i]));
                CHECK(std::isfinite(speed) && speed < 1.f);
                ++visible[kind];
                moving[kind] += speed > 1e-5f;
            }
            for (int k = 0; k < 2; ++k)
                CHECK_MSG(visible[k] && (moving[k] > 0) == (step == 2),
                          "Frame {}, stream {}: {} of {} pixels moving", step, k, moving[k], visible[k]);
        }
        Examples_DestroyVulkan(nullptr, ctx);
        return 0;
    }
    ExampleInputState input{};
    ExampleFpsCounter fps;
    ExampleMotionBlur blur{.shutterMs = 25.0f};
    float wind = 1.0f;
    bool paused = false;
    bool showSettings = false;
    uint64_t t0 = SDL_GetTicksNS();

    while (true)
    {
        uint64_t t1 = SDL_GetTicksNS();
        float dt = static_cast<float>(t1 - t0) / 1e9f;
        t0 = t1;
        Examples_BeginFrameInput(input);
        if (Examples_PollEvents(window, ctx, input))
            break;

        int height = static_cast<int>(ctx.renderer->GetSwapchainExtent().y);
        Examples_BeginControls(input, 16, std::max(16, height - (showSettings ? 250 : 106)));
        Examples_PushScale(input, 1);
        Examples_Text(input,
                      Format("Wind tree | {:.0f} FPS | refit {} rebuild {}", fps.Update(), gpu.GetDynamicRefitCount(),
                             gpu.GetDynamicRebuildCount()));
        Examples_Slider(input, paused ? "Wind on resume" : "Wind strength", wind, 0.0f, 2.0f, 0.05f, "x");
        Examples_Slider(input, "Shutter", blur.shutterMs, 0.0f, 100.0f, 1.0f, " ms");
        if (Examples_Button(input, paused ? "Resume wind" : "Hold exposure"))
            paused = !paused;
        Examples_SameLine(input);
        if (Examples_Button(input, showSettings ? "Hide renderer settings" : "Renderer settings"))
            showSettings = !showSettings;
        Examples_Text(input, FExampleOrbitCamera::kControlsText);
        if (showSettings)
        {
            if (raytracing && Examples_RendererSwitchButton(input, renderer))
                input.wantResizeOrRebuild = true;
            if (Examples_RendererFlagsControls(input, renderer, cfg))
                input.wantResizeOrRebuild = true;
        }
        Examples_PopScale(input);

        // A skipped swapchain acquire leaves the CPU upload queued. Keep the matching
        // GPU pose, instance transforms and shutter interval until that frame executes.
        if (!foliage.dirty)
        {
            foliage.dirty = foliage.writeIndices || (!paused && (wind != 0.0f || wind != foliage.strength));
            if (!paused)
            {
                blur.frameSeconds = std::min(dt, 0.05f);
                foliage.time += blur.frameSeconds;
                foliage.strength = wind;
            }
            if (foliage.dirty)
            {
                UpdateTree(gpu, tree, bark, foliage);
            }
        }

        bool const cameraChanged = camera.Update(input, dt);
        if (foliage.dirty || cameraChanged || input.wantResizeOrRebuild)
            ubo.accumulatedFrames = 0;
        else
            ubo.accumulatedFrames += ubo.ptSamplesPerPixel;
        CommitTree(gpu, tree, ground, bark, foliage.mesh, ubo, paused && !foliage.dirty);
        if (input.wantResizeOrRebuild)
        {
            RebuildGraph(ctx, ubo, gpu, cfg, input, foliage, renderer, blur);
            input.wantResizeOrRebuild = false;
        }
        Examples_UpdateCameraUBO(ubo, ctx.renderer.get(), camera, cfg);
        auto frame = ctx.renderer->GetFrame();
        Examples_NewFrame(window, ctx);
        if (ctx.renderer->GetFrame() != frame)
        {
            foliage.dirty = false;
            foliage.writeIndices = false;
        }
    }
    Examples_DestroyVulkan(window, ctx);
    return 0;
}
