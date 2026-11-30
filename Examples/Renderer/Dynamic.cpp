// Demonstrates CPU branch bending, GPU leaf flutter and instanced foliage with an adjustable shutter.
#include "../Shaders/DynamicFoliage.h"
#include "Examples.hpp"
#include "WindTree.hpp"

namespace
{
    struct FoliageUpdate
    {
        GeometryHandle mesh;
        float time{};
        float strength{1.0f};
        bool writeIndices{true};
        bool dirty{};
    };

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

    void CommitTree(GPUScene& gpu, WindTree::Tree const& tree, GeometryHandle ground, GeometryHandle bark,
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
    SDL_Window* window = SDL_CreateWindow(FOUNDATION_APPLICATION_TITLE("Dynamic Geometry - Wind Tree"), 1280, 720,
                                          Examples_SDLWindowFlagsVulkan);
    auto ctx = Examples_InitVulkan(window, argc, argv, RendererDesc{});

    GPUSceneDesc desc{};
    desc.primitivePageSize = 64u * 1024u;
    desc.dynamicGeometryPageSize = 256u * 1024u;
    desc.uploadPageSize = 256u * 1024u;
    desc.geometryReserve = 8;
    GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, desc);
    GeometryHandle ground{}, bark{};
    FoliageUpdate foliage{};
    WindTree::Tree tree;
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
        cfg.viewFlags &= ~kRasterRTFeatures;
    ExampleRenderer renderer = ExampleRenderer::Raster;
    FExampleOrbitCamera camera{.center = {-0.7f, 3.42f, 0.0f},
                               .radius = 11.3f,
                               .rot = angleAxis(radians(-10.0f), float3(1, 0, 0)),
                               .zNear = 0.02f,
                               .fovY = radians(42.0f)};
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
                tree.Pose(foliage.time, foliage.strength);
                gpu.BeginDynamicUpdate();
                gpu.UpdateDynamicMeshCPU(bark, tree.bark,
                                         foliage.writeIndices ? Span<const uint32_t>(tree.indices)
                                                              : Span<const uint32_t>{});
                gpu.UpdateDynamicMeshGPU(foliage.mesh, true, foliage.writeIndices);
                gpu.EndDynamicUpdate();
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
