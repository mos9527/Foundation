#pragma once
#include <Bindings/ImGui.hpp>

namespace Editor::UI
{
    void Setup(const char* fontPath);
    inline float Pixels(float logicalPixels) { return logicalPixels * ImGui::GetFontSize() / 13.f; }
    bool BeginPanel(const char* title, ImGuiWindowFlags flags = 0);
    bool ToolbarTab(const char* label, bool active, ImVec2 size = {});
    bool ModeButtons(const char* label, int& selected, std::initializer_list<const char*> modes,
                     void (*tooltip)(int) = nullptr);
    void Property(const char* label);
    bool LightPower(const char* label, float& value);
} // namespace Editor::UI
