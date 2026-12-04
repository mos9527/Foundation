#pragma once
#include <Bindings/ImGui.hpp>

namespace Editor::UI
{
    void Setup(const char* fontPath);
    float Pixels(float logicalPixels);
    bool BeginPanel(const char* title, ImGuiWindowFlags flags = 0);
    bool ToolbarTab(const char* label, bool active);
    void Property(const char* label);
    bool LightPower(const char* label, float& value);
} // namespace Editor::UI
