#pragma once
#include <Bindings/ImGui.hpp>

namespace Editor::UI
{
    void Setup(const char* fontPath);
    inline float Pixels(float logicalPixels) { return logicalPixels * ImGui::GetFontSize() / 13.f; }
    bool BeginPanel(const char* title, ImGuiWindowFlags flags = 0);
    bool ToolbarTab(const char* label, bool active);
    void Property(const char* label);
    bool LightPower(const char* label, float& value);
} // namespace Editor::UI
