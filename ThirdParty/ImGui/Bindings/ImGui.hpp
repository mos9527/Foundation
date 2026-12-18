#pragma once
#include <SDL3/SDL.h>
#include <imgui.h>

#include <Core/Container.hpp>
#include <RHICore/Device.hpp>
#include <RenderCore/Renderer.hpp>
/**
 * @brief Sampler type for added image.
 */
enum ImGui_ImplFoundation_ImageSampler
{
    ImGuiImplFoundationImageSamplerLinear = 0,
    ImGuiImplFoundationImageSamplerNearest = 1
};

/* -- Internals -- */
using ImGui_ImplFoundation_FrameImages = Foundation::Core::Vector<Foundation::Core::SharedPtr<void>>;
void ImGui_ImplFoundation_ImplUpdateTexture(ImTextureData* tex);
void ImGui_ImplFoundation_ImplPassSetup(Foundation::RenderCore::PassHandle self,
                                        Foundation::RenderCore::Renderer* renderer,
                                        Foundation::RenderCore::ResourceHandle vtxBuffer,
                                        Foundation::RenderCore::ResourceHandle idxBuffer,
                                        Foundation::RenderCore::ResourceHandle linSampler,
                                        Foundation::RenderCore::ResourceHandle nearSampler);
void ImGui_ImplFoundation_ImplPassRecord(Foundation::RenderCore::PassHandle self,
                                         Foundation::RenderCore::Renderer* renderer, bool clear,
                                         Foundation::RHI::RHICommandList* cmd,
                                         Foundation::RenderCore::ResourceHandle vtxBuffer,
                                         Foundation::RenderCore::ResourceHandle idxBuffer,
                                         ImGui_ImplFoundation_FrameImages& frameImages);
void ImGui_ImplFoundation_ImplCreateResources(Foundation::RenderCore::Renderer* renderer,
                                              Foundation::RenderCore::ResourceHandle& outVtxBuffer,
                                              Foundation::RenderCore::ResourceHandle& outIdxBuffer,
                                              Foundation::RenderCore::ResourceHandle& outLinearSampler,
                                              Foundation::RenderCore::ResourceHandle& outNearestSampler);
// ^^^ Internals

/* -- APIs -- */
/**
 * @breif Initialize global context (@ref TexturePool, etc.) for our ImGui backend
 *        Call this once context is created, within BeginSetup/EndSetup block of your @ref Renderer.
 *
 * @param device @ref RHIDevice of the @ref Renderer
 * @param window @ref SDL_Window
 * @param clear Whether to clear the render target before drawing.
 * @param dependOn (Optional) A pass to depend on. You may want this if the prior pass writes to resources ImGui may renderer
 *                 (e.g. through ImGui_ImplFoundation_AddImage). If the prior pass writes to the backbuffer as well, this
 *                 is not required as dependency will be automatically created.
 *
 * @note You _MUST_ call @ref ImGui_ImplFoundation_Shutdown before the destruction of @ref RHIDevice related objects.
 *       See @ref Examples::ImGui or other ImGui backend usage for reference.
 */
void ImGui_ImplFoundation_Init(Foundation::RHI::RHIDevice* device, SDL_Window* window);

/**
 * @brief Processes one SDL event and forwards it to ImGui.
 * @param event The SDL event to be processed.
 * @note You should call this for each SDL event in your main event loop,
 *       i.e. while (SDL_PollEvent(&event)) { ImGui_ImplFoundation_ProcessEvent(&event); }
 */
void ImGui_ImplFoundation_ProcessEvent(SDL_Event* event);
/**
 * @brief Starts a new ImGui frame.
 * @note You should call this once per frame, before any other ImGui calls.
 *       See @ref Examples::ImGui or other ImGui backend usage for reference.
 */
void ImGui_ImplFoundation_NewFrame();

/**
 * @brief Shuts down the ImGui backend and releases all resources.
 * @note You _MUST_ call @ref ImGui_ImplFoundation_Shutdown before the destruction of @ref RHIDevice related objects.
 *       See @ref Examples::ImGui or other ImGui backend usage for reference.
 */
void ImGui_ImplFoundation_Shutdown();

/**
 * @brief Registers a texture with the ImGui backend so it can be displayed in the UI.
 * @param textureView The texture view to be used.
 * @param sampler The sampler to be used for the texture.
 * @param colorSpace Encoding of sampled RGB. HDR10 images already contain PQ values for an HDR10 backbuffer.
 * @return An ImTextureID that you can use with ImGui::Image() and other functions.
 * @note The backend retains the sampled view and its backing image. The ID is unique to this registration.
 */
ImTextureID
ImGui_ImplFoundation_AddImage(Foundation::RHI::RHITextureView* textureView,
                              ImGui_ImplFoundation_ImageSampler sampler = ImGuiImplFoundationImageSamplerLinear,
                              Foundation::RHI::RHIColorSpace colorSpace = Foundation::RHI::RHIColorSpace::SrgbNonLinear);

/**
 * @brief Unregisters a texture from the ImGui backend.
 * @param textureID The ID returned by @ref ImGui_ImplFoundation_AddImage.
 * @note Draws queued this frame can still use the image. Each submitted frame keeps its descriptor
 *       and backing memory until its GPU fence completes. Later frames skip removed IDs.
 */
void ImGui_ImplFoundation_RemoveImage(ImTextureID textureID);

/**
 * @brief Creates a render pass that will draw the ImGui UI.
 * @tparam FSetup A callable type for custom render pass setup.
 *                You may want this when ImGui is the last pass of your @ref Renderer setup,
 *                as you can declare dependencies here.
 *                However - if your prior pass writes to the backbuffer as well - dependency will
 *                be automatically created and this won't be required.
 * @param renderer The main renderer object.
 * @param name A name for the pass, for debugging purposes.
 * @param clear Whether to clear the render target before drawing.
 */
template <typename FSetup, typename FRecordPrologue>
Foundation::RenderCore::PassHandle ImGui_ImplFoundation_CreatePass(Foundation::RenderCore::Renderer* renderer,
                                                                   Foundation::Core::StringView name, bool clear,
                                                                   FSetup&& setup, FRecordPrologue&& recordPrologue)
{
    using namespace Foundation;
    using namespace RenderCore;
    using namespace RHI;
    ResourceHandle vtxBuffer, idxBuffer, linSampler, nearSampler;
    ImGui_ImplFoundation_ImplCreateResources(renderer, vtxBuffer, idxBuffer, linSampler, nearSampler);
    return renderer->CreatePass(
        "ImGui", RHIDeviceQueueType::Graphics, 0u,
        [=](PassHandle self, Renderer* r)
        {
            ImGui_ImplFoundation_ImplPassSetup(self, r, vtxBuffer, idxBuffer, linSampler, nearSampler);
            setup(self, r);
        },
        [=, frames = Foundation::Core::Vector<ImGui_ImplFoundation_FrameImages>(GLOBAL_ALLOC)]
        (PassHandle self, Renderer* r, RHICommandList* cmd) mutable
        {
            // BeginExecute waited for the previous submission using this sync slot.
            auto sync = r->GetSync();
            while (frames.size() <= sync)
                frames.emplace_back(GLOBAL_ALLOC);
            auto& images = frames[sync];
            images.clear();
            recordPrologue(self, r, cmd);
            ImGui_ImplFoundation_ImplPassRecord(self, r, clear, cmd, vtxBuffer, idxBuffer, images);
        });
}

template <typename FSetup>
Foundation::RenderCore::PassHandle ImGui_ImplFoundation_CreatePass(Foundation::RenderCore::Renderer* renderer, Foundation::Core::StringView name, bool clear, FSetup&& setup)
{
    return ImGui_ImplFoundation_CreatePass(renderer, name, clear, std::forward<FSetup>(setup),
                                           Foundation::RenderCore::FRecordDefault{});
}


/**
 * @brief Applies a default, vaguely stylish theme to the ImGui context.
 * @note Call this after @ref ImGui_ImplFoundation_Init if you don't want to set up your own styles.
 */
void ImGui_ImplFoundation_SetupContextWithDefaultStyles();

namespace ImGui
{
    bool InputText(const char* label, Foundation::Core::String* str, ImGuiInputTextFlags flags = 0,
                   ImGuiInputTextCallback callback = nullptr, void* user_data = nullptr);
    bool InputTextMultiline(const char* label, Foundation::Core::String* str, const ImVec2& size = ImVec2(0, 0),
                            ImGuiInputTextFlags flags = 0, ImGuiInputTextCallback callback = nullptr,
                            void* user_data = nullptr);
    bool InputTextWithHint(const char* label, const char* hint, Foundation::Core::String* str,
                           ImGuiInputTextFlags flags = 0, ImGuiInputTextCallback callback = nullptr,
                           void* user_data = nullptr);
} // namespace ImGui
// ^^^ APIs
