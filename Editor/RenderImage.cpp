#include <Core/UUID.hpp>
#include <Fonts/PlexSansIcon.h>
#include <stb_image_write.h>
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    namespace
    {
        void SDLCALL ImagePathChosen(void*, const char* const* files, int filter)
        {
            SDL_Event event{};
            event.type = SDL_EVENT_USER;
            event.user.code = imagePathEvent;
            if (files && *files)
                event.user.data1 = SDL_strdup(*files);
            event.user.data2 = reinterpret_cast<void*>(intptr_t(files ? filter : -2));
            if (!SDL_PushEvent(&event))
                SDL_free(event.user.data1);
        }

        bool WriteImage(RenderedPixels const& pixels, const char* path, bool hdr)
        {
            char uuid[40];
            auto temporary = Format("{}.{}.tmp", path, FUUID::Generate().Format(uuid, sizeof(uuid)));
            struct Output
            {
                SDL_IOStream* file;
                bool ok;
            } out{SDL_IOFromFile(temporary.c_str(), "wb"), true};
            if (!out.file)
                return false;
            auto write = [](void* context, void* data, int bytes)
            {
                auto& out = *static_cast<Output*>(context);
                out.ok &= SDL_WriteIO(out.file, data, bytes) == size_t(bytes);
            };
            auto* buffer = (hdr ? pixels.hdr : pixels.png).Get();
            int w = int(pixels.extent.x), h = int(pixels.extent.y);
            int encoded = hdr
                ? stbi_write_hdr_to_func(write, &out, w, h, 4, buffer->Map<float>())
                : stbi_write_png_to_func(write, &out, w, h, 4, buffer->Map(), w * 4);
            if (SDL_CloseIO(out.file) && encoded && out.ok && SDL_RenamePath(temporary.c_str(), path))
                return true;
            SDL_RemovePath(temporary.c_str());
            return false;
        }
    } // namespace

    void Workspace::StartImageRender(int view)
    {
        if (!CanRenderImage(view))
            return;
        auto& source = View(view);
        if (view != gameView)
        {
            animation = view == poseView;
            Focus(view);
        }
        else
            ShowGameTab(true);
        renderCamera = view;
        still = ConstructUnique<CameraView>(GLOBAL_ALLOC);
        static_cast<CameraSettings&>(*still) = source;
        still->name = source.name;
        still->SetDisplay(Display::Rendered);
        auto& capture = still->stillImage.emplace();
        capture.camera = source.ResolveCamera(*scene, capture.pose);
        still->paused = false;
        still->sampleLimit = 0;
        still->ubo.accumulatedFrames = 0;
        if (still->pipeline != Pipeline::Progressive)
        {
            still->renderSamples = still->pipeline == Pipeline::Raster && still->enableTAA ? int(still->taa.sampleCount) : 1;
            still->renderSeconds = 0;
        }
        CancelPicks();
        still->Build(device, *pipelineCache, jobs.get(), *scene, source.BaseExtent());
        renderStart = ImGui::GetTime();
        renderElapsed = 0;
    }

    void Workspace::EndImageRender(bool gpuComplete)
    {
        if (!still)
            return;
        if (!gpuComplete)
            device->WaitIdle();
        still->graph->ReleaseAfterGPUCompletion();
        still->Destroy();
        still.reset();
        renderCamera = -1;
    }

    void Workspace::ChooseRenderPath(const char* name, const char* title)
    {
        static SDL_DialogFileFilter filters[] = {{"SDR PNG", "png"}, {"Linear Radiance HDR", "hdr"}};
        auto props = SDL_CreateProperties();
        SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, window);
        SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_FILTERS_POINTER, filters);
        SDL_SetNumberProperty(props, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER, IM_ARRAYSIZE(filters));
        SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_LOCATION_STRING, name);
        SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, title);
        SDL_ShowFileDialogWithProperties(SDL_FILEDIALOG_SAVEFILE, ImagePathChosen, nullptr, props);
        SDL_DestroyProperties(props);
    }

    void Workspace::SaveImageRender(const char* path, int filter)
    {
        if (!pendingSave)
            return;
        if (!path)
        {
            if (filter == -2)
            {
                LOG(Editor, LogError, "Could not open the render save dialog");
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Save rendered image", "Could not open the save dialog.", window);
            }
            pendingSave.reset();
            return;
        }

        String output(path);
        const char* ext = SDL_strrchr(path, '.');
        const bool hdr = ext && !SDL_strcasecmp(ext, ".hdr");
        const bool png = ext && !SDL_strcasecmp(ext, ".png");
        const bool saveHDR = hdr || (!png && filter == 1);
        if (!hdr && !png)
        {
            output += saveHDR ? ".hdr" : ".png";
            // Let the native chooser confirm overwriting the final, extended path.
            if (SDL_GetPathInfo(output.c_str(), nullptr))
            {
                ChooseRenderPath(output.c_str());
                return;
            }
        }
        if (!WriteImage(*pendingSave, output.c_str(), saveHDR))
        {
            LOG(Editor, LogError, "Could not write {}", output);
            ChooseRenderPath(output.c_str(), "Could not save image. Choose another name or location.");
            return;
        }
        LOG(Editor, LogInfo, "Saved {} ({} x {})", output, pendingSave->extent.x, pendingSave->extent.y);
        pendingSave.reset();
    }

    bool Workspace::DrawRenderProgress(int view)
    {
        const float side = ImGui::GetFrameHeight(), gap = ImGui::GetStyle().ItemSpacing.x;
        const float width = ImGui::GetContentRegionAvail().x;
        auto title = Format(PSI_CAMERA "  {}", still->name);
        if (width > ImGui::CalcTextSize(title.c_str()).x + UI::Pixels(180) + 2 * (side + gap))
        {
            if (UI::ToolbarTab(title.c_str(), view == ActiveView()))
                Focus(view);
            ImGui::SameLine();
        }

        const auto samples = still->ubo.accumulatedFrames;
        const int target = still->renderSamples;
        const char* unit = still->pipeline == Pipeline::Progressive ? "spp" : "frames";
        auto label = target ? Format("{} / {} {}    {:.1f} s", samples, target, unit, renderElapsed)
                            : Format("{} {}    {:.1f} s", samples, unit, renderElapsed);
        float fraction = target ? float(samples) / target : 0.f;
        if (still->renderSeconds)
            fraction = std::max(fraction, float(renderElapsed / still->renderSeconds));
        else if (!target)
            fraction = -float(ImGui::GetTime());
        const bool inlineButtons = width >= UI::Pixels(82) + 2 * (side + gap);
        const float barWidth = ImGui::GetContentRegionAvail().x - (inlineButtons ? 2 * (side + gap) : 0.f);
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImGui::GetColorU32(ImGuiCol_CheckMark, .45f));
        ImGui::ProgressBar(fraction, {std::max(1.f, barWidth), side}, label.c_str());
        ImGui::PopStyleColor();
        ImGui::SetItemTooltip("%s: %s", still->name.c_str(), label.c_str());
        if (inlineButtons)
            ImGui::SameLine();
        if (ImGui::Button(PSI_STEP_FORWARD, {side, side}))
            still->stillImage->capture = true;
        ImGui::SetItemTooltip("Finish now");
        ImGui::SameLine();
        bool close = ImGui::Button(PSI_REMOVE, {side, side});
        ImGui::SetItemTooltip("Cancel render");
        if (close)
            EndImageRender();
        return !close;
    }

    void Workspace::AdvanceImageRender()
    {
        if (!still)
            return;
        renderElapsed = ImGui::GetTime() - renderStart;
        const bool progressive = still->pipeline == Pipeline::Progressive;
        const uint32_t previous = still->reset || still->lastRevision != scene->revision ? 0 : still->ubo.accumulatedFrames;
        const uint32_t target = uint32_t(still->renderSamples);
        if (progressive && target > previous)
            still->ubo.ptSamplesPerPixel = std::min(still->ubo.ptSamplesPerPixel, target - previous);
        const uint32_t batch = progressive ? still->ubo.ptSamplesPerPixel : 1u;
        still->stillImage->capture |= (target && previous + batch >= target) ||
                                     (still->renderSeconds && renderElapsed >= still->renderSeconds);
        still->Render(*scene);
        if (still->stillImage->capture)
        {
            device->WaitIdle();
            pendingSave.emplace(std::move(still->stillImage->pixels));
            EndImageRender(true);
            ChooseRenderPath("render");
        }
    }
} // namespace Editor
