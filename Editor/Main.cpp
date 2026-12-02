#include <SDL3/SDL_main.h>
#include <cstdlib>
#include <cstring>
#include <imgui_impl_sdl3.h>
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    void Workspace::Swapchain()
    {
        int w, h;
        SDL_GetWindowSizeInPixels(window, &w, &h);
        if (w <= 0 || h <= 0)
            return;
        device->WaitIdle();
        swapchain.Reset();
        if (!surface)
            surface = device->CreateSurface({.windowHandle = window});
        auto formats = surface->GetSupportedFormats();
        auto selectedFormat = formats.front();
        for (auto const& f : formats)
            if ((f.format == RHIResourceFormat::R8G8B8A8Unorm || f.format == RHIResourceFormat::B8G8R8A8Unrom) &&
                f.colorSpace == RHIColorSpace::SrgbNonLinear)
            {
                selectedFormat = f;
                break;
            }
        swapchain = device->CreateSwapchain({.format = selectedFormat.format,
                                             .colorSpace = selectedFormat.colorSpace,
                                             .extents = {uint32_t(w), uint32_t(h)},
                                             .minBufferCount = 3,
                                             .presentMode = RHISwapchainPresentMode::Fifo,
                                             .surface = surface});
        if (presenter)
        {
            presenter->SetSwapchain(swapchain);
            composite->SetSwapchain(swapchain);
        }
        resize = false;
    }
    void Workspace::Initialize()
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
        pipelineCache = ConstructUnique<PipelineCache>(GLOBAL_ALLOC, *device.Get(), GLOBAL_ALLOC);
        jobs = ConstructUnique<JobSystem>(
            GLOBAL_ALLOC,
            JobSystemDesc{.workerCount = std::clamp(std::thread::hardware_concurrency(), 1u, 8u),
                          .maxJobs = 4096,
                          .maxBarriers = 64,
                          .readyQueueSize = 4096,
                          .allocator = GLOBAL_ALLOC,
                          .name = "Editor"});
        Swapchain();
        presenter = ConstructUnique<Presenter>(GLOBAL_ALLOC, device.Get(), swapchain, GLOBAL_ALLOC);
        RendererDesc desc{.asyncCompute = false, .threadCount = 0, .sharedPipelineCache = pipelineCache.get()};
        composite = ConstructUnique<Renderer>(GLOBAL_ALLOC, desc, device, swapchain, jobs.get(), GLOBAL_ALLOC);
        ImGui_ImplFoundation_SetupContextWithDefaultStyles();
        UI::Setup(app->ResolveRelativePathBase("Data/Fonts/Roboto-Medium.ttf").c_str());
        ImGui_ImplFoundation_Init(device.Get(), window);
        sceneIcons.Load(device.Get(), app->ResolveRelativePathBase("Data/Icons/SceneIcons.png"));
        // ImGui scales the font on DPI changes. Scale widget geometry in the same coordinate space.
        baseStyle = ImGui::GetStyle();
        composite->BeginSetup();
        ImGui_ImplFoundation_CreatePass(composite.get(), "Editor UI", true, FSetupDefault{});
        composite->EndSetup();
        views[poseView].name = "Editor view";
        auto& first = views[focused];
        first.name = "Camera 1";
        first.pipeline = device->GetCapabilities().raytracingInline ? Pipeline::Progressive : Pipeline::Raster;
        auto empty = ConstructUnique<Scene>(GLOBAL_ALLOC, device.Get(), jobs.get());
        empty->name = "Untitled";
        empty->Commit(true);
        Replace(std::move(empty));
    }
    void Workspace::Replace(UniquePtr<Scene> next, bool append)
    {
        device->WaitIdle();
        if (renderCamera >= 0)
            renderMessage = "The scene changed. Start a new image render.";
        still.reset();
        renderPath.clear();
        for (auto& [id, v] : views)
        {
            v.Destroy();
            v.metered = {};
            v.focusHoverStart = -1;
            v.rebuild = true;
        }
        prepare.reset();
        scene = std::move(next);
        scene->sceneIconTexture = scene->gpu->GetTexture2DPool()->Allocate(sceneIcons.view.Get());
        RendererDesc desc{.asyncCompute = false, .threadCount = 0, .sharedPipelineCache = pipelineCache.get()};
        prepare = ConstructUnique<Renderer>(GLOBAL_ALLOC, desc, device, RHIDeviceHandle<RHISwapchain>{}, jobs.get(),
                                            GLOBAL_ALLOC);
        prepare->BeginSetup();
        auto resources = CreateGPUSceneRendererResources(prepare.get(), scene->gpu.get());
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
        // Publish initial geometry before any input can schedule the next CPU deformation.
        prepare->BeginExecute();
        SubmitEditorGraph(*prepare);
        settleHistory = true;
        error.clear();
        selectedPass = -1;
        if (append)
            return;
        pinnedView = activeMaterial = -1;
        propertiesTab = animation ? PropertiesTab::Animation : PropertiesTab::Render;
        selected = -1;
        selectedPass = -1;
        track = strip = -1;
        clip = 0;
        playing = false;
        playhead = clipTime = 0;
        solo = scene->tracks.empty() && !scene->clips.empty();
        if (!scene->clips.empty())
            clipTime = scene->clips.front().start;
        dirty = false;
        error.clear();
        FrameSelected(true);
        for (auto& [id, v] : views)
        {
            v.lastSceneCamera = -1;
            v.BindCamera(id != poseView && !scene->cameras.empty() ? 0 : -1);
            v.viewLUT = scene->sdrViewLUT >= 0
                ? scene->sdrViewLUT
                : Postprocess::GetDefaultViewLUTIndex(Postprocess::ViewLUTDomain::SDR);
        }
    }
    void Workspace::Open(char const* path, FileEvent event)
    {
        if (event == environmentPathEvent)
        {
            device->WaitIdle();
            if (scene->LoadEnvironmentMap(path, error))
            {
                dirty = true;
                for (auto& [id, view] : views)
                    view.reset = true;
            }
            return;
        }
        auto const* ext = std::strrchr(path, '.');
        if (ext && SDL_strcasecmp(ext, ".vdb") == 0)
        {
            error = "This is an OpenVDB file. Convert its density grid to NanoVDB (.nvdb) to import it.";
            return;
        }
        bool volume = event == importVolumeEvent ||
            (ext && (SDL_strcasecmp(ext, ".nvdb") == 0 || SDL_strcasecmp(ext, ".nanovdb") == 0));
        bool append = volume || event == appendSceneEvent;
        bool frameVolume = volume && scene->order.empty();
        int firstNode = int(scene->nodes.size());
        SceneData incoming;
        if (!(volume ? incoming.LoadVolume(path, error) : incoming.Load(path, error)))
            return;
        auto next = ConstructUnique<Scene>(GLOBAL_ALLOC, device.Get(), jobs.get());
        if (append)
        {
            // Keep the live CPU and GPU snapshot usable until all incoming resources are ready.
            static_cast<SceneData&>(*next) = *scene;
            next->Append(std::move(incoming));
        }
        else
            static_cast<SceneData&>(*next) = std::move(incoming);
        bool source = append ? solo : next->tracks.empty() && !next->clips.empty();
        float time = append ? (source ? clipTime : playhead) : (source ? next->clips.front().start : 0.f);
        if (next->Upload(error, time, source && !next->clips.empty() ? (append ? clip : 0) : -1))
        {
            Replace(std::move(next), append);
            if (volume)
            {
                SelectNode(firstNode, false);
                if (frameVolume)
                    FrameSelected(true);
            }
        }
    }
    void Workspace::RebakeVolume(SceneVolume& volume)
    {
        auto next = volume;
        if (!next.Bake(error))
            return;
        device->WaitIdle();
        if (scene->gpu->Upload(*next.density, next.texture, scene->nodes[next.node].name.c_str()) !=
            GPUScene::Result::Ready)
        {
            error = "Could not upload the rebaked density texture.";
            return;
        }
        volume = std::move(next);
        error.clear();
        dirty = true;
    }
    void Workspace::Frame(float dt)
    {
        if (resize)
            Swapchain();
        auto status = composite->BeginExecute(presenter.get());
        if (!RHISwapchainResultMayPresent(status))
        {
            resize = true;
            return;
        }
        if (playing && !still)
        {
            float& time = solo ? clipTime : playhead;
            float begin = solo ? scene->clips[clip].start : 0, end = solo ? scene->clips[clip].end : scene->Duration();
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
        for (auto& [id, v] : views)
            v.visible = false;
        Draw();
        bool changedPose = dirty;
        if (dirty)
        {
            scene->Evaluate(solo ? clipTime : playhead, solo ? clip : -1);
            scene->Commit(false);
            dirty = false;
        }
        if (changedPose || settleHistory)
        {
            prepare->BeginExecute();
            SubmitEditorGraph(*prepare);
        }
        settleHistory = changedPose;
        for (auto& [id, v] : views)
        {
            if (!v.visible)
                continue;
            v.selected = scene->FirstInstance(selected);
            int picked = v.Render(*scene, editingLens);
            if (picked != -2)
            {
                if (!v.pickForMenu || picked >= 0)
                    SelectNode(picked, !v.pickForMenu);
                v.pickForMenu = false;
            }
        }
        AdvanceImageRender();
        SubmitEditorGraph(*composite);
        auto present = presenter->Present(composite->GetRenderCompleteSemaphore().Get());
        if (present != RHISwapchainResult::Success || status == RHISwapchainResult::Suboptimal)
            resize = true;
    }
    void Workspace::Shutdown()
    {
        device->WaitIdle();
        still.reset();
        for (auto& [id, v] : views)
            v.Destroy();
        prepare.reset();
        scene.reset();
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
    if (!SDL_Init(SDL_INIT_VIDEO))
        return 1;
    Editor::Workspace editor;
    editor.window = SDL_CreateWindow("Foundation Editor", 1440, 860,
                                     SDL_WINDOW_VULKAN | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_RESIZABLE |
                                         SDL_WINDOW_MAXIMIZED);
    if (!editor.window)
    {
        SDL_Quit();
        return 1;
    }
    editor.Initialize();
    int frames = -1;
    for (int i = 1; i < argc; i++)
    {
        if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc)
            frames = std::atoi(argv[++i]);
        else
            editor.Open(argv[i]);
    }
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
            if ((e.type == SDL_EVENT_MOUSE_BUTTON_UP && e.button.button == SDL_BUTTON_RIGHT) ||
                e.type == SDL_EVENT_WINDOW_FOCUS_LOST)
                SDL_SetWindowRelativeMouseMode(editor.window, false);
            if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST)
                for (auto& [id, view] : editor.views)
                {
                    view.drag = Editor::ViewportDrag::None;
                    view.pressedGizmoNode = -1;
                }
            if (e.type == SDL_EVENT_USER &&
                (e.user.code == Editor::openSceneEvent || e.user.code == Editor::appendSceneEvent ||
                 e.user.code == Editor::importVolumeEvent || e.user.code == Editor::environmentPathEvent))
            {
                editor.Open(static_cast<const char*>(e.user.data1), static_cast<Editor::FileEvent>(e.user.code));
                SDL_free(e.user.data1);
            }
            if (e.type == SDL_EVENT_USER && e.user.code == Editor::imagePathEvent)
            {
                editor.saveDialog = false;
                if (e.user.data1)
                {
                    if (editor.renderCamera >= 0 && editor.renderMessage.empty())
                        editor.renderPath = static_cast<char*>(e.user.data1);
                    SDL_free(e.user.data1);
                }
                if (e.user.data2)
                    editor.renderMessage = "Could not open the save dialog.";
            }
            if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
                editor.running = false;
            if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED)
                editor.resize = true;
            if (e.type == SDL_EVENT_DROP_FILE && e.drop.data)
            {
                auto* ext = std::strrchr(e.drop.data, '.');
                editor.Open(e.drop.data, ext && SDL_strcasecmp(ext, ".hdr") == 0 ? Editor::environmentPathEvent
                                                                                 : Editor::openSceneEvent);
            }
        }
        if (!editor.running)
            break;
        if (SDL_GetWindowFlags(editor.window) & SDL_WINDOW_MINIMIZED)
        {
            SDL_Delay(25);
            last = SDL_GetTicksNS();
            continue;
        }
        uint64_t now = SDL_GetTicksNS();
        editor.Frame(std::min(.1f, float(now - last) * 1e-9f));
        last = now;
        if (frames > 0)
            --frames;
    }
    editor.Shutdown();
    SDL_DestroyWindow(editor.window);
    SDL_Quit();
    return 0;
}
