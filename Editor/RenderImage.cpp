#include <Core/UUID.hpp>
#include <stb_image_write.h>
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    namespace
    {
        void SDLCALL ImagePathChosen(void*, const char* const* files, int)
        {
            SDL_Event event{};
            event.type = SDL_EVENT_USER;
            event.user.code = imagePathEvent;
            if (files && *files)
                event.user.data1 = SDL_strdup(*files);
            if (!files)
                event.user.data2 = reinterpret_cast<void*>(1);
            if (!SDL_PushEvent(&event))
                SDL_free(event.user.data1);
        }

        void ChooseImagePath(SDL_Window* window, bool hdr, const char* name)
        {
            static const SDL_DialogFileFilter pngFilter{"PNG image", "png"}, hdrFilter{"Radiance HDR", "hdr"};
            SDL_ShowSaveFileDialog(ImagePathChosen, nullptr, window, hdr ? &hdrFilter : &pngFilter, 1, name);
        }

        bool WriteImage(CameraView& view, const char* path)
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
            auto* buffer = view.graph->DerefResource(view.readback).Get<RHIBuffer*>();
            int w = int(view.extent.x), h = int(view.extent.y);
            int encoded = view.imageTarget == ImageTarget::HDR
                ? stbi_write_hdr_to_func(write, &out, w, h, 4, buffer->Map<float>())
                : stbi_write_png_to_func(write, &out, w, h, 4, buffer->Map(), w * 4);
            if (SDL_CloseIO(out.file) && encoded && out.ok && SDL_RenamePath(temporary.c_str(), path))
                return true;
            SDL_RemovePath(temporary.c_str());
            return false;
        }
    } // namespace

    void Workspace::DrawImageRender()
    {
        if (openRender)
        {
            if (renderCamera < 0)
                renderCamera = focused;
            renderMessage.clear();
            renderPath.clear();
            auto& source = views[renderCamera];
            float scale = 100.f / source.resolutionPercent;
            renderExtent = {uint32_t(std::max(1l, std::lround(source.extent.x * scale))),
                            uint32_t(std::max(1l, std::lround(source.extent.y * scale)))};
            ImGui::OpenPopup("Render image");
            openRender = false;
        }
        ImGui::SetNextWindowSizeConstraints(
            {UI::Pixels(300), 0}, {std::max(UI::Pixels(300), ImGui::GetMainViewport()->WorkSize.x * .75f), FLT_MAX});
        if (!ImGui::BeginPopupModal("Render image", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            return;
        auto& source = views[renderCamera];
        ImGui::Text("%s  /  %s    %u x %u",
                    renderCamera == poseView ? "Editor view"
                        : renderCamera       ? "Camera B"
                                             : "Camera A",
                    pipelineNames[int(source.pipeline)], renderExtent.x, renderExtent.y);
        if (!renderMessage.empty())
        {
            ImGui::TextWrapped("%s", renderMessage.c_str());
            if (ImGui::Button("Close"))
            {
                renderCamera = -1;
                ImGui::CloseCurrentPopup();
            }
        }
        else if (still)
        {
            ImGui::Text("Rendering    %u %s    %.1f s", still->ubo.accumulatedFrames,
                        still->pipeline == Pipeline::Progressive ? "spp" : "frames", ImGui::GetTime() - renderStart);
            if (ImGui::Button("Save now"))
                still->copyStill = true;
            ImGui::SameLine();
            if (ImGui::Button("Cancel"))
            {
                device->WaitIdle();
                still.reset();
                renderPath.clear();
                renderCamera = -1;
                ImGui::CloseCurrentPopup();
            }
        }
        else
        {
            ImGui::BeginDisabled(saveDialog);
            if (ImGui::RadioButton("SDR PNG", !renderHDR))
                renderHDR = false;
            ImGui::SameLine();
            if (ImGui::RadioButton("Linear HDR", renderHDR))
                renderHDR = true;
            bool progressive = source.pipeline == Pipeline::Progressive;
            if (progressive)
            {
                ImGui::InputInt("Samples per pixel", &renderSamples);
                ImGui::InputInt("Time limit (seconds)", &renderSeconds);
                ImGui::TextDisabled("0 disables a limit.");
                renderSamples = std::max(0, renderSamples);
                renderSeconds = std::max(0, renderSeconds);
            }
            if (ImGui::Button("Render image..."))
            {
                saveDialog = true;
                ChooseImagePath(window, renderHDR, renderHDR ? "render.hdr" : "render.png");
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel"))
            {
                renderCamera = -1;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndDisabled();
            if (!renderPath.empty())
            {
                const char* ext = renderHDR ? ".hdr" : ".png";
                if (renderPath.size() < 4 || SDL_strcasecmp(renderPath.c_str() + renderPath.size() - 4, ext) != 0)
                {
                    renderPath += ext;
                    // The native overwrite prompt covered the typed name, before the extension was added.
                    if (SDL_GetPathInfo(renderPath.c_str(), nullptr))
                    {
                        saveDialog = true;
                        ChooseImagePath(window, renderHDR, renderPath.c_str());
                        renderPath.clear();
                        ImGui::EndPopup();
                        return;
                    }
                }
                still = ConstructUnique<CameraView>(GLOBAL_ALLOC);
                static_cast<CameraSettings&>(*still) = source;
                still->SetDisplay(Display::Rendered);
                still->imageTarget = renderHDR ? ImageTarget::HDR : ImageTarget::PNG;
                still->paused = false;
                still->sampleLimit = 0;
                still->ubo.ptSamplesPerPixel = 1;
                still->Build(device, jobs.get(), *scene, renderExtent);
                renderStart = ImGui::GetTime();
            }
        }
        ImGui::EndPopup();
    }

    void Workspace::AdvanceImageRender()
    {
        if (!still)
            return;
        bool progressive = still->pipeline == Pipeline::Progressive;
        int target = progressive                                      ? renderSamples
            : still->pipeline == Pipeline::Raster && still->enableTAA ? int(still->taa.sampleCount)
                                                                      : 1;
        uint32_t previous = still->reset || still->lastRevision != scene->revision ? 0 : still->ubo.accumulatedFrames;
        still->copyStill |= (target > 0 && previous + 1 >= uint32_t(target)) ||
            (progressive && renderSeconds > 0 && ImGui::GetTime() - renderStart >= renderSeconds);
        still->Render(*scene);
        sequence.Boundary(device.Get());
        if (still->copyStill)
        {
            device->WaitIdle();
            bool saved = WriteImage(*still, renderPath.c_str());
            renderMessage = saved ? Format("Saved {} ({} x {})", renderPath, renderExtent.x, renderExtent.y)
                                  : Format("Could not write {}", renderPath);
            LOG(Editor, saved ? LogInfo : LogError, "{}", renderMessage);
            still.reset();
            renderPath.clear();
        }
    }
} // namespace Editor
