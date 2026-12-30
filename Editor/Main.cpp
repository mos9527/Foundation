#include <SDL3/SDL_main.h>
#include <cstdlib>
#include <cstring>
#include <imgui_impl_sdl3.h>
#include <Asset/Importer/Parallel.hpp>
#include "SceneJob.hpp"
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    void EnableEditorShaderDumps(PipelineCache& cache)
    {
        auto directory = cache.GetDevice().mApp.ResolveRelativePathBase("Cache/ShaderBinaries");
        if (!cache.EnableShaderBinaryDump(directory))
        {
            LOG(Editor, LogWarn, "Cannot enable shader binary dumps in {}", directory);
            return;
        }
        LOG(Editor, LogInfo, "Shader binaries: {}", cache.GetShaderBinaryDumpDirectory());
    }

    void Workspace::Swapchain()
    {
        int w, h;
        SDL_GetWindowSizeInPixels(window, &w, &h);
        if (w <= 0 || h <= 0)
            return;
        device->WaitIdle();
        if (!surface || refreshDisplay)
        {
            // VulkanSurface caches the formats and present modes of the current display.
            composite.reset();
            swapchain.Reset();
            surface.Reset();
            surface = device->CreateSurface({.windowHandle = window});
            using enum RHISwapchainPresentMode;
            const auto modes = surface->GetSupportedPresentModes();
            vsyncOffMode = Fifo;
            for (auto mode : {Tearing, Mailbox})
                if (std::ranges::find(modes, mode) != modes.end())
                {
                    vsyncOffMode = mode;
                    break;
                }
        }
        auto formats = surface->GetSupportedFormats();
        auto supported = [&](RHIColorSpace space, std::initializer_list<RHIResourceFormat> preferences)
            -> Optional<RHISurfaceFormat>
        {
            for (auto format : preferences)
            {
                RHISurfaceFormat candidate{format, space};
                if (std::ranges::find(formats, candidate) != formats.end())
                    return candidate;
            }
            return {};
        };
        using enum RHIResourceFormat;
        auto hdr = supported(RHIColorSpace::Hdr10St2084, {A2B10G10R10Unorm, A2R10G10B10Unorm});
        auto sdr = supported(RHIColorSpace::SrgbNonLinear,
                             {R8G8B8A8Unorm, B8G8R8A8Unrom, A2B10G10R10Unorm, A2R10G10B10Unorm});
        auto props = SDL_GetWindowProperties(window);
        const bool knownHDR = SDL_HasProperty(props, SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN);
        const bool windowHDR = SDL_GetBooleanProperty(props, SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN, false);
        hdrAvailable = hdr && (windowHDR || !knownHDR);
        const bool useHDR = hdrAvailable && hdrPreference.value_or(windowHDR);
        CHECK_MSG(useHDR || sdr, "No compatible SDR swapchain format");
        const auto selectedFormat = useHDR ? *hdr : *sdr;
        const auto presentMode = vsync ? RHISwapchainPresentMode::Fifo : vsyncOffMode;
        // UI setup depends on the output format and the back buffer count, which can vary by present mode.
        if (swapchain && (swapchain->mDesc.colorSpace != selectedFormat.colorSpace ||
                          swapchain->mDesc.format != selectedFormat.format ||
                          swapchain->mDesc.presentMode != presentMode))
            composite.reset();
        swapchain.Reset();
        swapchain = device->CreateSwapchain({.format = selectedFormat.format,
                                             .colorSpace = selectedFormat.colorSpace,
                                             .extents = {uint32_t(w), uint32_t(h)},
                                             .minBufferCount = 3,
                                             .presentMode = presentMode,
                                             .surface = surface});
        if (presenter)
            presenter->SetSwapchain(swapchain);
        else
            presenter = ConstructUnique<Presenter>(GLOBAL_ALLOC, device.Get(), swapchain, GLOBAL_ALLOC);
        if (composite)
            composite->SetSwapchain(swapchain);
        else
        {
            LOG(Editor, LogInfo, "Display output: {} ({}, {}), present mode: {}, window HDR: {}, HDR10 surface: {}",
                useHDR ? "HDR10" : "SDR", selectedFormat.format, selectedFormat.colorSpace, presentMode,
                knownHDR ? (windowHDR ? "enabled" : "disabled") : "unknown", hdr.has_value());
            RendererDesc desc{.asyncCompute = false, .threadCount = 0, .sharedPipelineCache = pipelineCache.get()};
            composite = ConstructUnique<Renderer>(GLOBAL_ALLOC, desc, device, swapchain, jobs.get(), GLOBAL_ALLOC);
            composite->BeginSetup();
            ImGui_ImplFoundation_CreatePass(composite.get(), "Editor UI", true, FSetupDefault{});
            composite->EndSetup();
        }
        resize = refreshDisplay = false;
    }
    bool Workspace::Initialize(Optional<Pipeline> initialPipeline)
    {
        app = ConstructUnique<VulkanApplication>(GLOBAL_ALLOC, GLOBAL_ALLOC, false, "Foundation Editor");
        auto adapters = app->EnumerateDevices();
        CHECK(!adapters.empty());
        auto id = adapters.front().id;
        for (auto const& a : adapters)
            if (a.type == RHIDeviceType::Discrete)
            {
                id = a.id;
                break;
            }
        device = app->CreateDevice({.id = id});
        auto caps = device->GetCapabilities();
        if (!caps.meshShaders && !caps.raytracingInline)
        {
            LOG(Editor, LogError, "Editor requires mesh shaders or hardware ray queries.");
            return false;
        }
        pipelineCache = ConstructUnique<PipelineCache>(GLOBAL_ALLOC, *device.Get(), GLOBAL_ALLOC);
        EnableEditorShaderDumps(*pipelineCache);
        jobs = ConstructUnique<JobSystem>(
            GLOBAL_ALLOC,
            JobSystemDesc{.workerCount = std::clamp(std::thread::hardware_concurrency(), 1u, 8u),
                          .maxJobs = 4096,
                          .maxBarriers = 64,
                          .readyQueueSize = 4096,
                          .allocator = GLOBAL_ALLOC,
                          .name = "Editor"});
        // Renderer waits can execute jobs on the calling thread. Keep file import off that pool.
        importJobs = ConstructUnique<JobSystem>(GLOBAL_ALLOC, JobSystemDesc{.workerCount = 1, .maxJobs = 1024,
            .maxBarriers = 16, .readyQueueSize = 1024, .allocator = GLOBAL_ALLOC, .name = "Asset import"});
        // The import coordinator helps process each batch. Leave CPU headroom for the live viewports.
        auto importConcurrency = Asset::ImportConcurrency();
        libraryJobs = ConstructUnique<JobSystem>(GLOBAL_ALLOC, JobSystemDesc{.workerCount = 1,
            .allocator = GLOBAL_ALLOC, .name = "Asset library"});
        importWorkers = ConstructUnique<JobSystem>(GLOBAL_ALLOC, JobSystemDesc{.workerCount = importConcurrency - 1,
            .allocator = GLOBAL_ALLOC, .name = "Asset preparation"});
        ImGui_ImplFoundation_SetupContextWithDefaultStyles();
        UI::Setup(app->ResolveRelativePathBase("Data/Fonts/Roboto-Medium.ttf").c_str());
        ImGui_ImplFoundation_Init(device.Get(), window);
        Swapchain();
        sceneIcons.Load(device.Get(), app->ResolveRelativePathBase("Data/Editor/Icons/SceneIcons.png"));
        // ImGui scales the font on DPI changes. Scale widget geometry in the same coordinate space.
        baseStyle = ImGui::GetStyle();
        auto& first = views[focused];
        first.name = "Camera 1";
        launchPipeline = initialPipeline;
        viewRetirement = ConstructUnique<GPUSceneBuffers::Retirement>(GLOBAL_ALLOC, device.Get(), GLOBAL_ALLOC);
        CreateEmptyScene();
        LoadScript(app->ResolveRelativePathBase("Data/Editor/Packages/Timeline/editor.lua").c_str(), PackageID::Timeline);
        LoadScript(app->ResolveRelativePathBase("Data/Editor/Packages/Animator/editor.lua").c_str(),
                   PackageID::Animator);
        LoadScript(app->ResolveRelativePathBase("Data/Editor/Packages/TriLight/editor.lua").c_str(), PackageID::TriLight);
        return true;
    }
    void Workspace::CreateEmptyScene()
    {
        scene = ConstructUnique<Scene>(GLOBAL_ALLOC, device.Get(), jobs.get());
        scene->name = "Untitled";
        scene->Commit();
        scene->sceneIconTexture = scene->gpu->GetTexture2DPool()->Allocate(sceneIcons.view.Get());
        ConfigureViews(false);
        ResetDocument();
    }
    void Workspace::UnloadScene()
    {
        // AdvanceLoads has drained uploads and observed the last viewport and still-render submissions.
        LOG(Editor, LogInfo, "Unloading '{}' ({} meshes, {} textures, {} volumes)", scene->name, scene->meshes.size(),
            scene->textureHandles.size(), scene->volumes.size());
        CancelProbeBake();
        probePreview.Reset();
        completedTask = nullptr;
        pendingProbes.reset();
        publishedProbes.reset();
        probeDiagnostics.clear();
        bakingProbes.reset();
        importingProbe = false;
        selectedProbe = 0;
        probeDrag = {};
        draftProbe = {};
        requestProbeBake = clearProbes = false;
        CancelLightmap();
        ClearLightmap();
        for (auto& [id, v] : views)
            v.lightmap.reset();
        reflectionBakeTarget = 0;
        EndImageRender(true);
        for (auto& [id, view] : views)
        {
            if (view.graph)
                view.graph->ReleaseAfterGPUCompletion();
            view.Destroy();
        }
        prepare->ReleaseAfterGPUCompletion();
        prepare.reset();
        environmentHandles = {};
        environmentFailed = false;
        editingLens = nullptr;
        history = {};
        editFields = 0;
        scriptGesture = false;
        animationEdit = PanelMount::Window;
        distanceDrag.reset();
        documentPath.clear();
        library.reset();
        selectedAsset.clear();
        scene.reset();
        ++documentGeneration;
        LOG(Editor, LogInfo, "Released outgoing scene and viewport GPU resources");
    }
    UniquePtr<Renderer> BuildScenePreparation(RHIApplicationScopedHandle<RHIDevice> const& device, PipelineCache& cache,
                                              JobSystem* jobs, GPUScene& gpu)
    {
        RendererDesc desc{.asyncCompute = false, .threadCount = 0, .sharedPipelineCache = &cache};
        auto prepare =
            ConstructUnique<Renderer>(GLOBAL_ALLOC, desc, device, RHIDeviceHandle<RHISwapchain>{}, jobs, GLOBAL_ALLOC);
        prepare->BeginSetup();
        auto resources = CreateGPUSceneRendererResources(prepare.get(), &gpu);
        BuildGPUSceneUpdatePass(prepare.get(), resources);
        if (resources.tlas != kInvalidHandle)
            BuildGPUSceneAccelerationStructureUpdatePass(prepare.get(), resources);
        else
            prepare->CreatePass(
                "Publish scene", RHIDeviceQueueType::Graphics, 0,
                [=](PassHandle p, Renderer* g)
                {
                    if (resources.hasDynamicGeometry)
                        g->BindBufferShaderRead(p, resources.dynamicPrimitiveBuffer,
                                                RHIPipelineStageBits::VertexShader);
                },
                FRecordDefault{});
        prepare->EndSetup();
        return prepare;
    }

    void Workspace::ConfigureViews(bool append)
    {
        EndImageRender(viewCheckpoint != 0);
        auto& gpu = *scene->gpu;
        GraphFeatures features{gpu.HasDynamicGeometry(), gpu.HasDynamicTextures(),
                               !scene->volumes.empty(), gpu.GetProbeVolumeCount() != 0, gpu.HasNormalizedReflections(),
                               gpu.GetTLAS(), gpu.GetTexture2DPool()->GetStats().capacity,
                               gpu.GetTexture3DPool()->GetStats().capacity,
                               gpu.GetTextureCubePool()->GetStats().capacity};
        bool rebuild = !prepare || features != graphFeatures;
        graphFeatures = features;
        CancelPicks();
        for (auto& [id, v] : views)
        {
            v.reset = true;
            v.metered = {};
            v.focusHoverStart = -1;
            if (rebuild)
            {
                if (v.graph && viewCheckpoint) v.graph->ReleaseAfterGPUCompletion();
                v.Destroy();
                v.rebuild = true;
            }
        }
        if (rebuild)
        {
            if (prepare && viewCheckpoint) prepare->ReleaseAfterGPUCompletion();
            prepare = BuildScenePreparation(device, *pipelineCache, jobs.get(), *scene->gpu);
        }
        // Publish initial geometry before any input can schedule the next CPU deformation.
        prepare->BeginExecute();
        SubmitEditorGraph(*prepare);
        settleHistory = true;
        error.clear();
        selectedPass = -1;
        if (append)
            return;
        focusTimeline = (!scene->clips.empty() || !scene->tracks.empty()) && timelineOpen;
        pinnedView = activeMaterial = -1;
        propertiesTab = PropertiesTab::Render;
        selection.Replace();
        selectedPass = -1;
        track = strip = -1;
        clip = 0;
        playing = false;
        timelineChanged = true;
        previewPlayers.clocks.clear();
        timelinePinned = false;
        timelinePlayer = 0;
        playhead = clipTime = 0;
        solo = scene->AuditionOnOpen();
        if (!scene->clips.empty())
            clipTime = scene->clips.front().start;
        dirty = false;
        error.clear();
        FrameSelected(true);
        const bool rayQueries = device->GetCapabilities().raytracingInline;
        if (scene->renderSettings.Empty())
        {
            CameraSettings defaults;
            defaults.pipeline = rayQueries ? Pipeline::Progressive : Pipeline::Raster;
            defaults.InheritSceneView(*scene);
            scene->renderSettings.Capture(defaults, {});
        }
        for (auto& [id, v] : views)
        {
            v.lastSceneCamera = -1;
            v.BindCamera(!scene->cameras.empty() ? 0 : -1);
            scene->renderSettings.Apply(v, gpu.textureStreaming, rayQueries, launchPipeline);
            v.display = Display::Rendered;
            v.engineOutputs = {};
            v.config.probeDebug = 0;
            v.paused = false;
            v.rebuild = true;
        }
        observedRenderSettings = scene->renderSettings;
    }
    bool Workspace::CheckBakeMipBudget(const char* operation)
    {
        auto reason = scene->gpu->FixedTextureBudgetError();
        if (reason.empty()) return true;
        error = Format("{} could not start. {}", operation, reason);
        return false;
    }

    void Workspace::Frame(float dt)
    {
        if (cookJob.IsValid() && cookJob.IsDone())
        {
            if (!cookError.empty())
                error = std::move(cookError);
            cookJob = {};
        }
        if (resize || refreshDisplay)
            Swapchain();
        auto status = composite->BeginExecute(presenter.get());
        if (!RHISwapchainResultMayPresent(status))
        {
            resize = true;
            return;
        }
        bool preparingLighting = !loads.empty() && loads.front()->kind == AssetLoad::Kind::Lighting;
        bool loadingOnly = viewCheckpoint || !scene || !library ||
            std::any_of(loads.begin(), loads.end(), [](auto const& load)
                        { return load->kind == AssetLoad::Kind::Open || load->kind == AssetLoad::Kind::Restore; });
        if (!loadingOnly)
            SyncTimeline();
        if (!loadingOnly && !game && !still && !solo)
            for (auto& [id, clock] : previewPlayers.clocks)
                dirty |= clock.playing;
        if (solo && playing && !game && !still && !loadingOnly)
        {
            float& time = solo ? clipTime : playhead;
            auto transport = PreviewTransport();
            float begin = transport.begin, end = transport.end;
            time += dt;
            if (time > end)
            {
                if (loop && end > begin)
                    time = begin + std::fmod(time - begin, end - begin);
                else
                {
                    time = end;
                    playing = false;
                }
            }
            dirty = true;
        }
        previewVisible = false;
        ImGui_ImplFoundation_NewFrame();
        float scale = SDL_GetWindowDisplayScale(window) / std::max(.01f, ImGui::GetIO().DisplayFramebufferScale.x);
        if (scale > 0 && scale != uiScale)
        {
            auto& style = ImGui::GetStyle();
            // Restore base metrics before scaling to avoid cumulative rounding across monitors.
            Array<ImVec4, ImGuiCol_COUNT> colors;
            std::copy_n(style.Colors, ImGuiCol_COUNT, colors.begin());
            style = baseStyle;
            std::copy(colors.begin(), colors.end(), style.Colors);
            style.ScaleAllSizes(scale);
            uiScale = scale;
        }
        ImGui::NewFrame();
        tracePreviewRequested = false;
        environmentPreview = false;
        for (auto& [id, v] : views)
        {
            // Freeze the first displayed total before drawing the completed batch.
            if (v.pipeline == Pipeline::Progressive && v.AtSampleLimit())
                v.traceTimer.Pause();
            v.visible = false;
        }
        if (!loadingOnly)
        {
            Draw(dt);
            if (!game)
            {
                SyncRenderSettings();
                FinishGesture();
            }
            if (!preparingLighting)
                preparingLighting = PrepareViewLighting();
        }
        if (!library && loads.empty())
            DrawProjectChooser();
        DrawLoading();
        // AdvanceLoads drives GPUScene::Poll between frames. A bake pins the original primitive order
        // until its borrowed BLASes are released, including cancellation and reflection captures.
        bool const baking = BakeModeLocked();
        bool geometryReady = true;
        if (!loadingOnly && device->GetCapabilities().raytracingInline)
        {
            auto& gpu = *scene->gpu;
            float active;
            auto status = gpu.QueryStaticMeshLOD(active);
            if (status != GPUScene::Result::Ready && status != GPUScene::Result::InProgress)
            {
                error = "Could not build the requested BLAS LOD. Keeping the previous geometry.";
                for (auto& [id, v] : views)
                    v.blasLODError = active;
                CancelLightmap();
                CancelProbeBake();
                requestProbeBake = false;
                reflectionBakeTarget = 0;
            }
            float requested = BakeModeLocked() ? 0.f : views.at(focused).blasLODError;
            geometryReady = gpu.SetStaticMeshLOD(requested) == GPUScene::Result::Ready;
            auto revision = gpu.StaticMeshLODRevision();
            if (blasLODRevision != revision)
            {
                blasLODRevision = revision;
                settleHistory = true;
                for (auto& [id, v] : views)
                    v.reset = true;
                if (game) game->view.reset = true;
                if (still) still->reset = true;
            }
        }
        const bool fixedPT = !loadingOnly && scene->gpu->textureStreaming.PathTracingMip() >= 0;
        const bool fixedPreview = fixedPT && tracePreviewRequested;
        const bool fixedStill = still && (!still->TracesPaths() || fixedPT);
        const bool fixedJob = fixedStill || lightmapJob || requestProbeBake || reflectionBakeTarget || probeBake.Active();
        String textureError;
        const bool texturesReady = loadingOnly || scene->gpu->BeginTextureFrame(fixedJob || fixedPreview, &textureError);
        if (!textureError.empty())
        {
            if (fixedJob)
            {
                error = Format("{} stopped. {}", fixedStill ? "Still render" : lightmapJob ? "Lightmap bake" : "Probe bake", textureError);
                CancelLightmap();
                requestProbeBake = false;
                reflectionBakeTarget = 0;
                CancelProbeBake();
                bakingProbes.reset();
                jobTimer.Pause();
            }
            if (!fixedPreview && scene->gpu->textureStreaming.fixed)
            {
                scene->gpu->textureStreaming.fixed = false;
                if (!fixedJob) error = Format("Fixed residency disabled. {}", textureError);
            }
        }
        if (lightmapJob && !preparingLighting && (loadingOnly || game || still || playing || !loads.empty() || viewCheckpoint))
            CancelLightmap();
        if (!preparingLighting && texturesReady && (!baking || geometryReady))
        {
            AdvanceProbes();
            if (!dirty)
            {
                if (lightmapJob)
                    AdvanceLightmap();
                if (!game && loads.empty() && !viewCheckpoint)
                    PublishLightmap();
            }
        }
        PlaySession::RenderPose renderPose(game && !loadingOnly ? &game->session : nullptr);
        bool changedPose = !loadingOnly && (game ? game->session.needsPublish : dirty);
        if (changedPose)
        {
            if (game)
            {
                game->publishedTick = game->session.ticks;
                game->session.needsPublish = false;
            }
            else
            {
                if (timelineChanged)
                    SyncTimeline();
                if (!scripts.Evaluate(*scene, solo ? clipTime : playhead, solo ? clip : -1, &previewPlayers,
                                      still ? 0 : dt))
                {
                    playing = false;
                    for (auto& [id, clock] : previewPlayers.clocks)
                        clock.playing = false;
                }
                if (!solo)
                    FocusTimeline(timelinePlayer);
                dirty = false;
            }
            scene->Commit();
            if (probeBake.Active() && probeBakeStamp != scene->BakeStamp(true))
            {
                CancelProbeBake();
                reflectionBakeTarget = 0;
                bakingProbes.reset();
                jobTimer.Pause();
                error = "Probe bake cancelled because a lighting contributor changed.";
            }
            if (lightmap || lightmapJob || scene->lightmap.field)
                CheckLightmap();
            if (graphFeatures.normalizedReflections != scene->gpu->HasNormalizedReflections() ||
                graphFeatures.texturesCube != scene->gpu->GetTextureCubePool()->GetStats().capacity)
                ConfigureViews(true);
        }
        if (lightmapExport)
            AdvanceLightmapExport();
        if (!loadingOnly && (changedPose || settleHistory))
        {
            prepare->BeginExecute();
            SubmitEditorGraph(*prepare);
        }
        if (!loadingOnly)
            settleHistory = changedPose;
        // Generate world-space guides once from the pose each visible camera is about to render.
        scriptLines.clear();
        if (showScriptGizmos && !loadingOnly &&
            std::any_of(views.begin(), views.end(), [](const auto& entry) { return entry.second.visible; }))
        {
            String diagnostic;
            auto context = ScriptState();
            for (auto& [id, package] : scripts.Packages())
                if (!package->BuildGizmos(context, scriptLines, diagnostic, true))
                    LOG(Editor, LogError, "{}", diagnostic);
        }
        // Rendering can outrun fixed updates. Keep one progressive batch per animated pose.
        // A paused session or a tick without a scene update can converge normally.
        bool const repeatPlayPose = game && !game->session.paused && !changedPose &&
            game->publishedTick == game->session.ticks;
        // A bake may pin the current descriptors while another view changes pipeline.
        auto lightingReady = [&](CameraView const& v)
        {
            return !scene->environmentMap || !scene->useEnvironmentMap ||
                   (v.pipeline == Pipeline::Raster ? environmentHandles.specular.IsValid()
                                                   : environmentHandles.conditional.IsValid());
        };
        // The live inspector can request a different graph after the viewport has drawn its UI.
        if (!loadingOnly && game && game->view.visible && !game->view.rebuild && lightingReady(game->view) &&
            (texturesReady || !fixedPT || !game->view.TracesPaths()))
            game->view.Render(*scene, nullptr, {}, repeatPlayPose);
        if (!GameTab() && !loadingOnly)
        {
            selection.BuildInstanceMask(scene->instanceNodes, selectionMask);
            if (showSceneStatistics)
                statistics.Update(*scene->gpu, selectionMask);
        }
        for (auto& [id, v] : views)
        {
            if (loadingOnly || !v.visible || v.rebuild || !lightingReady(v) ||
                (!texturesReady && fixedPT && v.TracesPaths()))
            {
                v.traceTimer.Pause();
                continue;
            }
            for (const auto& line : scriptLines)
                v.lightGizmos.push_back({line.a, line.b, line.color, {}});
            int picked = v.Render(*scene, editingLens, selectionMask, repeatPlayPose);
            if (picked != -2 && v.assetDrop)
                FinishViewportDrop(v);
            else if (picked != -2 && v.pickerTicket)
                objectPicker.Submit(std::exchange(v.pickerTicket, 0), documentGeneration,
                                    size_t(picked) < scene->nodes.size() ? scene->nodes[picked].documentID : 0);
            else if (picked != -2 && !objectPicker.ticket)
                ApplyViewportPick(picked, v.pickMode);
        }
        if (!previewVisible || game) audioPreview.reset();
        SubmitEditorGraph(*composite);
        auto present = presenter->Present(composite->GetRenderCompleteSemaphore().Get());
        if (present != RHISwapchainResult::Success || status == RHISwapchainResult::Suboptimal)
            resize = true;
        // The pane presents the last completed sample batch and its matching count before advancing.
        if (fixedStill && !textureError.empty())
            EndImageRender(); // The submitted UI can still reference the last rendered image.
        else if (!loadingOnly && (!still || lightingReady(*still)) && (texturesReady || !fixedStill))
            AdvanceImageRender();
    }
    void Workspace::Shutdown()
    {
        CancelLightmap();
        audioPreview.reset();
        StopPlay();
        for (auto& load : loads)
            load->cancelled = true;
        importJobs->Join();
        importJobs.reset();
        importWorkers.reset();
        libraryJobs->Join();
        libraryJobs.reset();
        if (scene)
            scene->gpu->Join();
        loads.clear();

        device->WaitIdle();
        CancelProbeBake();
        probePreview.Reset();
        ClearLightmap();
        for (auto& [id, v] : views)
            v.lightmap.reset();
        EndImageRender(true);
        pendingSave.reset();
        for (auto& [id, v] : views)
            v.Destroy();
        prepare.reset();
        scene.reset();
        viewRetirement.reset();
        composite.reset();
        presenter.reset();
        sceneIcons.Reset();
        ImGui_ImplFoundation_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        swapchain.Reset();
        surface.Reset();
        jobs->Join();
        jobs.reset();
        pipelineCache.reset();
        device.Reset();
        app.reset();
    }
} // namespace Editor
int main(int argc, char** argv)
{
    Editor::ConsoleLog console;
    if (argc >= 2 && std::strcmp(argv[1], "--job") == 0)
    {
        if (argc != 4 || !Editor::IsDocumentPath(argv[2]))
        {
            std::fprintf(stderr, "Usage: Editor --job project.fndoc job.json\n");
            return 2;
        }
        return Editor::RunSceneJob(argv[2], argv[3]);
    }
    if (argc >= 2 && (std::strcmp(argv[1], "--batchmode") == 0 || std::strcmp(argv[1], "-batchmode") == 0))
    {
        if (argc != 3 || !Editor::IsDocumentPath(argv[2]))
        {
            LOG(Editor, LogError, "Usage: Editor --batchmode project.fndoc");
            return 2;
        }
        String error;
        auto project = Editor::OpenBatchProject(argv[2], error);
        if (!project || !project->CookAssets(error))
        {
            LOG(Editor, LogError, "{}: {}", argv[2], error.empty() ? "Project has no asset folder." : error.c_str());
            return 1;
        }
        std::printf("Cooked %zu project assets for %s\n", project->Entries()->size(), argv[2]);
        LOG(Editor, LogInfo, "Cooked {} project assets for {}", project->Entries()->size(), argv[2]);
        return 0;
    }
    int frames = -1;
    Optional<Editor::Pipeline> initialPipeline;
    char const* project = nullptr;
    Vector<String> imports(GLOBAL_ALLOC);
    for (int i = 1; i < argc; ++i)
    {
        const StringView arg = argv[i];
        constexpr StringView rendererPrefix = "--renderer=";
        if (arg == "--renderer" || arg.starts_with(rendererPrefix))
        {
            StringView value;
            if (arg.starts_with(rendererPrefix))
                value = arg.substr(rendererPrefix.size());
            else
                value = i + 1 < argc ? argv[++i] : "";
            // The command line follows the order in the viewport's renderer menu.
            if (value == "0")
                initialPipeline = Editor::Pipeline::Progressive;
            else if (value == "1")
                initialPipeline = Editor::Pipeline::Realtime;
            else if (value == "2")
                initialPipeline = Editor::Pipeline::Raster;
            else
            {
                LOG(Editor, LogError, "Expected --renderer 0 (PPT), 1 (RTPT) or 2 (Raster).");
                return 2;
            }
            continue;
        }
        if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc)
        {
            frames = std::atoi(argv[++i]);
            continue;
        }
        const bool explicitProject = arg == "--project";
        if (explicitProject && (++i == argc || !*argv[i] || StringView(argv[i]).starts_with("--")))
        {
            LOG(Editor, LogError, "Expected a project directory or .fndoc after --project.");
            return 2;
        }
        namespace fs = std::filesystem;
        std::error_code ec;
        const auto path = fs::u8path(argv[i]);
        const auto status = fs::status(path, ec);
        // Leave missing asset filenames for import. Use --project for new folders with extensions.
        const bool newFolder = status.type() == fs::file_type::not_found && !path.has_extension() &&
                               !arg.empty() && !arg.starts_with('-');
        if (explicitProject || Editor::IsDocumentPath(argv[i]) || fs::is_directory(status) || newFolder)
        {
            if (project)
            {
                LOG(Editor, LogError, "Specify one project folder or .fndoc file.");
                return 2;
            }
            project = argv[i];
        }
        else
            imports.emplace_back(argv[i]);
    }
    if (!project && frames >= 0)
    {
        LOG(Editor, LogError, "Editor --frames requires a project folder or .fndoc file.");
        return 2;
    }
    if (!SDL_Init(SDL_INIT_VIDEO))
    {
        LOG(Editor, LogError, "Could not initialize video: {}", SDL_GetError());
        return 1;
    }
    // Controller support is optional on machines without a gamepad backend.
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD))
        LOG(Editor, LogWarn, "Gamepad input unavailable: {}", SDL_GetError());
    Editor::Workspace editor{.console = console};
    editor.window = SDL_CreateWindow("Foundation Editor", 1440, 860,
                                     SDL_WINDOW_VULKAN | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_RESIZABLE |
                                         SDL_WINDOW_MAXIMIZED);
    if (!editor.window)
    {
        LOG(Editor, LogError, "Could not create the Editor window: {}", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    if (!editor.Initialize(initialPipeline))
    {
        SDL_DestroyWindow(editor.window);
        SDL_Quit();
        return 1;
    }
    editor.pendingImports = std::move(imports);
    if (project)
        editor.OpenProject(project, frames < 0);
    else
        editor.ChooseProjectFolder();
    uint64_t last = SDL_GetTicksNS();
    while (editor.running && frames != 0)
    {
        SDL_Event e;
        editor.relativeMotion = {};
        while (SDL_PollEvent(&e))
        {
            ImGui_ImplFoundation_ProcessEvent(&e);
            if (e.type == SDL_EVENT_MOUSE_MOTION && SDL_GetWindowRelativeMouseMode(editor.window))
            {
                editor.relativeMotion.x += e.motion.xrel;
                editor.relativeMotion.y += e.motion.yrel;
            }
            if ((e.type == SDL_EVENT_MOUSE_BUTTON_UP && e.button.button == SDL_BUTTON_RIGHT &&
                 !(editor.GameTab() && editor.game->session.viewOptions.captureMouse)) ||
                e.type == SDL_EVENT_WINDOW_FOCUS_LOST)
                SDL_SetWindowRelativeMouseMode(editor.window, false);
            if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST)
            {
                if (editor.game)
                    editor.game->session.ClearInput();
                for (auto& [id, view] : editor.views)
                {
                    view.drag = Editor::ViewportDrag::None;
                    view.pressedGizmoNode = -1;
                }
            }
            if (e.type == SDL_EVENT_USER &&
                (e.user.code == Editor::projectFolderEvent || e.user.code == Editor::projectFolderFailedEvent))
            {
                editor.choosingFolder = false;
                auto* path = static_cast<char const*>(e.user.data1);
                if (uintptr_t(e.user.data2) == editor.documentGeneration && path)
                {
                    if (e.user.code == Editor::projectFolderFailedEvent)
                        editor.error = path;
                    else
                        editor.OpenProject(path);
                }
                SDL_free(e.user.data1);
            }
            if (e.type == SDL_EVENT_USER &&
                (e.user.code == Editor::openSceneEvent || e.user.code == Editor::appendSceneEvent ||
                 e.user.code == Editor::importVolumeEvent || e.user.code == Editor::environmentPathEvent ||
                 e.user.code == Editor::openScriptEvent || e.user.code == Editor::projectImportEvent))
            {
                if (e.user.code == Editor::projectImportEvent)
                {
                    if (uintptr_t(e.user.data2) == editor.documentGeneration)
                        editor.RequestAsset(static_cast<char const*>(e.user.data1), true);
                }
                else
                    editor.Open(static_cast<const char*>(e.user.data1), static_cast<Editor::FileEvent>(e.user.code));
                SDL_free(e.user.data1);
            }
            if (e.type == SDL_EVENT_USER && (e.user.code == Editor::loadProbeEvent || e.user.code == Editor::saveProbeEvent))
            {
                if (uintptr_t(e.user.data2) == editor.documentGeneration && e.user.data1)
                    editor.ProbeFile(static_cast<const char*>(e.user.data1), e.user.code == Editor::saveProbeEvent);
                SDL_free(e.user.data1);
            }
            if (e.type == SDL_EVENT_USER && e.user.code == Editor::exportReflectionEvent)
            {
                if (uintptr_t(e.user.data2) == editor.documentGeneration && e.user.data1)
                    editor.ExportReflectionHDR(static_cast<const char*>(e.user.data1));
                SDL_free(e.user.data1);
            }
            if (e.type == SDL_EVENT_USER && e.user.code == Editor::imagePathEvent)
            {
                editor.SaveImageRender(static_cast<const char*>(e.user.data1), int(reinterpret_cast<intptr_t>(e.user.data2)));
                SDL_free(e.user.data1);
            }
            if (e.type == SDL_EVENT_USER &&
                (e.user.code == Editor::saveDocumentEvent || e.user.code == Editor::cookSceneEvent))
            {
                bool cook = e.user.code == Editor::cookSceneEvent;
                using Command = Editor::Workspace::DocumentCommand;
                if (uintptr_t(e.user.data2) == editor.documentGeneration &&
                    editor.CanExecute(cook ? Command::Cook : Command::Save))
                {
                    auto* path = static_cast<const char*>(e.user.data1);
                    if (cook)
                        editor.CookScene(path);
                    else
                        editor.SaveDocument(path);
                }
                SDL_free(e.user.data1);
            }
            if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
                editor.running = false;
            if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED)
                editor.resize = true;
            if (e.type == SDL_EVENT_WINDOW_HDR_STATE_CHANGED || e.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED)
                editor.refreshDisplay = true;
            if (e.type == SDL_EVENT_DROP_FILE && e.drop.data)
                editor.ImportPath(e.drop.data);
        }
        if (!editor.running)
            break;
        editor.AdvanceLoads();
        if (editor.DocumentReady() && !editor.pendingImports.empty())
        {
            auto pending = std::exchange(editor.pendingImports, Vector<String>(GLOBAL_ALLOC));
            for (auto const& path : pending)
                editor.ImportPath(path.c_str());
        }
        if (SDL_GetWindowFlags(editor.window) & SDL_WINDOW_MINIMIZED)
        {
            SDL_Delay(25);
            last = SDL_GetTicksNS();
            continue;
        }
        uint64_t now = SDL_GetTicksNS();
        editor.Frame(std::min(.1f, float(now - last) * 1e-9f));
        last = now;
        if (frames > 0 && editor.loads.empty())
            --frames;
    }
    const int result = frames >= 0 && (!editor.library || !editor.error.empty()) ? 1 : 0;
    if (result && !editor.error.empty())
        LOG(Editor, LogError, "{}", editor.error);
    editor.Shutdown();
    SDL_DestroyWindow(editor.window);
    SDL_Quit();
    return result;
}
