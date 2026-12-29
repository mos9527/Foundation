#pragma once
#include <Bindings/ImGui.hpp>
#include <imgui_impl_sdl3.h>
#include "Examples.hpp"

inline void Examples_InitImGui(SDL_Window* window, ExampleVulkanContext& ctx)
{
    ImGui_ImplFoundation_SetupContextWithDefaultStyles();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigDpiScaleFonts = false;
    auto& style = ImGui::GetStyle();
    style.FramePadding = {6, 4};
    style.ItemSpacing = {6, 5};
    style.Colors[ImGuiCol_TextDisabled] = {.65f, .68f, .72f, 1};
    auto& colors = style.Colors;
    colors[ImGuiCol_CheckMark] = colors[ImGuiCol_TabSelectedOverline] = {1, .7f, .38f, 1};
    colors[ImGuiCol_TabSelected] = colors[ImGuiCol_TabDimmedSelected] = {.40f, .28f, .19f, 1};
    colors[ImGuiCol_TabHovered] = colors[ImGuiCol_HeaderHovered] = {.50f, .33f, .20f, 1};
    colors[ImGuiCol_SliderGrab] = {.60f, .40f, .23f, 1};
    colors[ImGuiCol_SliderGrabActive] = {.80f, .51f, .25f, 1};
    ImGui_ImplFoundation_Init(ctx.device.Get(), window);
}

// Route events before updating the orbit camera or handling viewer shortcuts.
inline bool Examples_BeginImGuiFrame(SDL_Window* window, ExampleVulkanContext& ctx, ExampleInputState& input)
{
    Examples_BeginFrameInput(input);
    if (Examples_PollEvents(window, ctx, input, nullptr, ImGui_ImplFoundation_ProcessEvent))
        return false;
    ImGui_ImplFoundation_NewFrame();
    auto& io = ImGui::GetIO();
    // Limit the panel to about a third of a small high-DPI viewport.
    ImGui::GetStyle().FontScaleDpi = std::clamp(SDL_GetDisplayContentScale(SDL_GetDisplayForWindow(window)), 1.f,
                                                std::max(1.f, io.DisplaySize.x / 1060.f));
    ImGui::NewFrame();
    if (io.WantCaptureMouse)
    {
        input.orbitDelta = input.panDelta = {};
        input.zoomDelta = 0;
    }
    if (io.WantCaptureKeyboard)
    {
        input.move = {};
        input.pressedKeyCount = 0;
    }
    return true;
}

inline void Examples_ShutdownImGui(ExampleVulkanContext& ctx)
{
    ctx.renderer.reset();
    ImGui_ImplFoundation_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
}
