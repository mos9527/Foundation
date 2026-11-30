// Demonstrates loading a glTF/GLB/FSCN into GPUScene with selectable renderers
#include <Editor/Runtime/GPUScene.hpp>
#include <RenderCore/ImmediateContext.hpp> // For ImmediateReadback
#include <Renderer/Renderer.hpp>
#include <Renderer/Rasterizer.hpp>
#include <Renderer/ProgressivePathtracer.hpp>
#include <algorithm>
#include <argh.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include "Examples.hpp"

static constexpr const char* kTempScenePath = "Cache/GPUSceneGLTF.fscn";

StringView SceneExtensionFromMagic(Span<const unsigned char> head)
{
    uint32_t magic = 0;
    if (head.size() < sizeof(magic))
        return ".gltf";
    std::memcpy(&magic, head.data(), sizeof(magic));
    return magic == kSceneMagic ? ".fscn" : ".gltf";
}

String PrepareScenePayload(RHIApplication const& app, JobSystem* jobs, StringView path)
{
    auto dot = path.find_last_of('.');
    auto sep = path.find_last_of("/\\");
    if (dot != StringView::npos && (sep == StringView::npos || dot > sep) && path.substr(dot) == ".fscn")
        return String(path);

    String scenePayloadPath = app.ResolveRelativePathBase(kTempScenePath);
    if (auto slash = scenePayloadPath.find_last_of("/\\"); slash != String::npos && slash > 0)
        app.CreateDirectory(scenePayloadPath.substr(0, slash));

    {
        MemoryMappedFile sceneFile(scenePayloadPath, 256ull * 1024ull * 1024ull /* grows on demand */);
        FImportedScene writeScene(sceneFile, GLOBAL_ALLOC);
        LoadScene(app, jobs, path, writeScene, GLOBAL_ALLOC);
    }
    return scenePayloadPath;
}

float ApertureRadiusFromFStop(float fStop, float sensorHeight, float fovY)
{
    if (fStop <= 0.0f || sensorHeight <= 0.0f)
        return 0.0f;

    float focalLength = (0.5f * sensorHeight) / std::tan(fovY * 0.5f);
    return focalLength / (2.0f * fStop);
}

void ApplySceneCamera(FImportedScene const& scene, RendererUBO& ubo, FExampleOrbitCamera& camera)
{
    auto cameras = scene.GetCameras();
    if (!cameras.empty())
    {
        FCamera const& src = cameras.front();
        float3 dir = src.transform.rotation * float3(0, 0, 1);
        camera.rot = src.transform.rotation;
        camera.center = src.transform.transform - dir;
        camera.radius = 1.0f;
        camera.fovY = src.fovY;
        camera.zNear = 0.01f;
        ubo.aperture =
            src.lensEnabled ? ApertureRadiusFromFStop(src.fStop, src.sensorHeightMm * 1e-3f, src.fovY) : 0.0f;
        ubo.focalDistance = src.focusDistance;
        ubo.apertureBlades = src.apertureBlades;
        ubo.apertureRotation = src.apertureRotation;
        ubo.apertureRatio = src.apertureRatio;
        return;
    }
}

ResourceHandle RebuildGraph(ExampleVulkanContext& ctx, RendererUBO& ubo, GPUScene& gpu, RendererConfig& cfg,
                            RendererOutputs& outputs, ExampleInputState& input, ExampleRenderer renderer,
                            bool headless, float scaling = 1.0f)
{
    if (!headless)
        Examples_ResetRenderer(ctx, RendererDesc{});
    ctx.renderer->BeginSetup();
    if (!headless)
    {
        cfg.renderExtent = Examples_RenderExtent(ctx.renderer->GetSwapchainExtent(), scaling);
    }
    auto gpuResources = CreateGPUSceneRendererResources(ctx.renderer.get(), &gpu);
    Example_BuildExampleRenderer(renderer, ctx.renderer.get(), &ubo, gpuResources, cfg, outputs);
    ResourceHandle output = Examples_BuildTonemappingPass(ctx.renderer.get(), &ubo, outputs, !headless);
    if (!headless)
        RenderUtils::createCSDebugTextPassBackBuffer(ctx.renderer.get(), "Debug Text", Examples_HudLines(input));
    ctx.renderer->EndSetup();
    return output;
}

int main(int argc, char** argv)
{
    // --- Command line ---------------------------------------------------------------------
    // Positional: <scene path> (glTF/GLB/FSCN). Omit it to get a native file picker (windowed mode only).
    //   -r, --renderer <index>   Initial renderer: 0 = Progressive PT, 1 = Raster, 2 = Realtime PT (default: 1)
    // Headless single-image render (no window):
    //   --headless               Render one image and exit (implied when -o/--output is given)
    //   -o, --output  <path>     Output PNG path (default: render.png)
    //   -w, --width   <px>       Output width  (default: 1920)
    //       --height  <px>       Output height (default: 1080)
    //   -s, --samples <n>        Path-tracer samples to accumulate (default: 256)
    // Handle -h/--help before scene selection; shared GPU options are handled by Examples_InitVulkan.
    argh::parser cmdl;
    cmdl.add_params({"-o", "--output", "-w", "--width", "--height", "-s", "--samples", "-g", "--gpu",
                     "-r", "--renderer"});
    cmdl.parse(argc, argv);

    if (cmdl[{"-h", "--help"}])
    {
        Println("Usage: {} [options] [scene path]", argv[0]);
        Println("Scene path: glTF/GLB/FSCN file; omit to open a file picker in windowed mode.");
        Println("Options:");
        Println("\t-h, --help\t\tShow this help message");
        Println("\t-r, --renderer <index>\tInitial renderer: 0 = Progressive PT, 1 = Raster, 2 = Realtime PT (default: 1)");
        Println("\t    --headless\t\tRender one image and exit (requires a scene path)");
        Println("\t-o, --output <path>\tOutput PNG path; implies --headless (default: render.png)");
        Println("\t-w, --width <px>\t\tOutput width (default: 1920)");
        Println("\t    --height <px>\tOutput height (default: 1080)");
        Println("\t-s, --samples <n>\tPath-tracer samples to accumulate (default: 256)");
        Println("\t    --ssr, --ssgi, --rts\tEnable screen reflections, diffuse GI, or RT shadows (default on)");
        Println("\t    --no-ssr, --no-ssgi, --no-rts\tDisable reflections, diffuse GI, or RT shadows");
        Println("\t    --no-raster-denoise\tShow raw sampled direct lighting and diffuse GI");
        Println("\t    --no-raster-history\tRun raster RELAX with spatial filtering only");
        Println("\t-g, --gpu <id>\t\tSpecify GPU device index");
        Println("\t-l, --list-gpus\t\tList available GPU devices");
        return 0;
    }

    uint32_t renderWidth = 1920u;
    uint32_t renderHeight = 1080u;
    uint32_t sampleCount = 256u;
    cmdl({"-w", "--width"}, renderWidth) >> renderWidth;
    cmdl({"--height"}, renderHeight) >> renderHeight;
    cmdl({"-s", "--samples"}, sampleCount) >> sampleCount;
    renderWidth = std::max(renderWidth, 1u);
    renderHeight = std::max(renderHeight, 1u);
    sampleCount = std::max(sampleCount, 1u);
    String outputPath = "render.png";
    if (auto out = cmdl({"-o", "--output"}))
        outputPath = out.str();
    const bool headless = cmdl[{"--headless"}] || static_cast<bool>(cmdl({"-o", "--output"}));

    ExampleRenderer renderer = ExampleRenderer::Raster;
    if (cmdl[{"-r", "--renderer"}])
    {
        Println("Missing renderer index. Use -r/--renderer 0, 1, or 2.");
        return 1;
    }
    if (auto selectedRenderer = cmdl({"-r", "--renderer"}))
    {
        int rendererIndex = 1;
        if (!(selectedRenderer >> rendererIndex) || rendererIndex < 0 || rendererIndex > 2)
        {
            Println("Invalid renderer index '{}'. Expected 0 (Progressive PT), 1 (Raster), or 2 (Realtime PT).",
                    selectedRenderer.str());
            return 1;
        }
        // Match the Editor's CLI indices, which differ from ExampleRenderer's enum order.
        switch (rendererIndex)
        {
        case 0: renderer = ExampleRenderer::ProgressivePT; break;
        case 1: renderer = ExampleRenderer::Raster; break;
        case 2: renderer = ExampleRenderer::RealtimePT; break;
        }
    }

    String scenePathArg;
    if (auto positional = cmdl(1))
        scenePathArg = positional.str();
    else if (!headless)
        scenePathArg = Examples_PromptForFile({"Scenes", "glb;gltf;fscn"}, "PickedScene", &SceneExtensionFromMagic);

    if (scenePathArg.empty())
    {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Missing scene path",
                                 "No scene selected. Pick a glTF/GLB/FSCN file, or pass one as the first argument.",
                                 nullptr);
        return 1;
    }
    SDL_Window* window = headless ? nullptr
                                  : SDL_CreateWindow(FOUNDATION_APPLICATION_TITLE("GPUScene glTF Viewer"), 1280, 720,
                                                     Examples_SDLWindowFlagsVulkan);

    auto ctx = Examples_InitVulkan(window, argc, argv, RendererDesc{});
    // Prepare scene file
    String path = PrepareScenePayload(*ctx.app, ctx.jobs.get(), scenePathArg);
    MemoryMappedFile sceneFile(path, MemoryMappedAccess::ReadOnly);
    FImportedScene scene(sceneFile, GLOBAL_ALLOC);
    LoadFSCN(scene);
    {
        GPUSceneDesc desc = CalculateSceneGPUDesc(scene, ctx.device->GetCapabilities());
        GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, desc);

        FSceneGPUResources resources;
        UploadSceneResources(scene, gpu, resources);
        gpu.Join();
        if (FLight const* environment = scene.GetEnvironmentLight();
            environment && environment->HasEnvironmentTexture())
            UploadSceneEnvironment(scene, *environment, gpu);

        RendererUBO ubo{.adaptiveThreshold = 0.10f};
        ubo.ptSamplesPerPixel = 1;

        RendererConfig cfg{};
        cfg.rasterDenoise = !cmdl[{"--no-raster-denoise"}];
        cfg.rasterDenoiseTemporal = !cmdl[{"--no-raster-history"}];
        if (cmdl[{"--ssr"}])
            cfg.viewFlags |= ViewFlagsBits::EnableRasterRTScreenReflections;
        if (cmdl[{"--ssgi"}])
            cfg.viewFlags |= ViewFlagsBits::EnableRasterRTScreenIndirect;
        if (cmdl[{"--rts"}])
            cfg.viewFlags |= ViewFlagsBits::EnableRasterRTShadows;
        if (cmdl[{"--no-ssr"}])
            cfg.viewFlags &= ~ViewFlagsBits::EnableRasterRTScreenReflections;
        if (cmdl[{"--no-ssgi"}])
            cfg.viewFlags &= ~ViewFlagsBits::EnableRasterRTScreenIndirect;
        if (cmdl[{"--no-rts"}])
            cfg.viewFlags &= ~ViewFlagsBits::EnableRasterRTShadows;
        FExampleOrbitCamera camera{.center = {0.0f, 0.5f, 0.0f},
                                   .radius = 5.0f,
                                   .rot = normalize(angleAxis(radians(-18.0f), float3(1, 0, 0))),
                                   .zNear = 0.01f,
                                   .fovY = radians(50.0f)};
        RendererOutputs outputs{};
        ApplySceneCamera(scene, ubo, camera);
        CommitSceneToGPU(scene, gpu, resources, ubo);
        ExampleInputState input{};
        if (headless)
        {
            cfg.renderExtent = RHIExtent2D{renderWidth, renderHeight};
            const ResourceHandle output =
                RebuildGraph(ctx, ubo, gpu, cfg, outputs, input, renderer, true /* headless */);
            // Accumulate
            for (uint32_t f = 0; f < sampleCount; ++f)
            {
                Examples_UpdateCameraUBO(ubo, ctx.renderer.get(), camera, cfg);
                Examples_NewFrame(ctx.renderer.get());
                ubo.accumulatedFrames += ubo.ptSamplesPerPixel;
                Print("\rSample {}/{} ({:.0f}%)   ", f + 1, sampleCount,
                           100.0f * static_cast<float>(f + 1) / static_cast<float>(sampleCount));
                std::fflush(stdout);
            }
            Println("");
            ctx.renderer->WaitForFrame();
            // Readback and save the image
            {
                auto* outputTex = ctx.renderer->DerefResource(output).Get<RHITexture*>();
                const size_t dataSize = static_cast<size_t>(renderWidth) * renderHeight * 4;
                ImmediateReadback readback(ctx.device.Get(), dataSize + 16);
                readback.Begin();
                {
                    auto* cmd = readback.ctx.Get();
                    cmd->BeginTransition();
                    cmd->SetImageTransition(outputTex,
                                            {.srcAccess = RHIResourceAccessBits::RenderTargetWrite,
                                             .dstAccess = RHIResourceAccessBits::TransferRead,
                                             .srcStage = RHIPipelineStageBits::RenderTargetOutput,
                                             .dstStage = RHIPipelineStageBits::Transfer,
                                             .srcImgLayout = RHITextureLayout::RenderTarget,
                                             .dstImgLayout = RHITextureLayout::TransferSrc,
                                             .srcImgRange = RHITextureSubresourceRange::Create()});
                    cmd->EndTransition();
                }
                char* pixels = readback.Readback(outputTex, dataSize,
                                                 RHITextureSubresourceLayer{.aspect = RHITextureAspectFlagBits::Color},
                                                 RHIOffset2D{}, cfg.renderExtent);
                readback.End();
                readback.WaitIdle();
                Examples_DumpAndOpenImage(*ctx.app, outputPath, cfg.renderExtent, pixels);
            }
        }
        else
        {
            ExampleFpsCounter fps;
            uint64_t t0 = SDL_GetTicksNS();
            float scaling = 1.00f;
            float maxSamples = 0u;
            bool paused = false;
            cfg.ptRenderPaused = &paused;
            while (true)
            {
                uint64_t t1 = SDL_GetTicksNS();
                float dt = static_cast<float>(t1 - t0) / 1e9f;
                t0 = t1;
                Examples_BeginFrameInput(input);
                if (Examples_PollEvents(window, ctx, input))
                    break;
                if (camera.Update(input, dt) /* moved */)
                    ubo.accumulatedFrames = 0u, paused = false;
                else if (!paused)
                    ubo.accumulatedFrames += ubo.ptSamplesPerPixel;
                if (input.wantResizeOrRebuild)
                {
                    input.wantResizeOrRebuild = paused = false;
                    ubo.accumulatedFrames = 0u;
                    RebuildGraph(ctx, ubo, gpu, cfg, outputs, input, renderer, false /* headless */, scaling);
                }
                Examples_UpdateCameraUBO(ubo, ctx.renderer.get(), camera, cfg);
                // Debug Text
                Examples_Text(input,
                              Format("{} meshes, {} instances, {} textures   {:.0f} FPS {} Samples",
                                          scene.GetMeshes().size(), scene.GetInstances().size(),
                                          scene.GetTextures().size(), fps.Update(), ubo.accumulatedFrames));
                if (Examples_RendererSwitchButton(input, renderer))
                    input.wantResizeOrRebuild = true;
                if (Examples_RendererFlagsControls(input, renderer, cfg))
                {
                    input.wantResizeOrRebuild = true;
                    ubo.accumulatedFrames = 0u;
                    paused = false;
                }
                float const maxScaling = Examples_MaxRenderScale(ctx.renderer->GetSwapchainExtent());
                input.wantResizeOrRebuild |=
                    Examples_Slider(input, "Resolution", scaling, 0.10f, maxScaling, 0.05f, "x", false);
                if (Examples_Slider(input, "Samples", maxSamples, 0.0f, 128.0f, 1.0f))
                {
                    ubo.accumulatedFrames = 0u;
                    paused = false;
                }
                // Auto pause
                if (maxSamples > 0.0f && ubo.accumulatedFrames >= maxSamples)
                    paused = true;
                Examples_NewFrame(window, ctx);
            }
        }
    }
    Examples_DestroyVulkan(window, ctx);
    return 0;
}
