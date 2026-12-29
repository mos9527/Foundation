#pragma once
#include <Bindings/ImGui.hpp>

namespace Editor::UI
{
    void Setup(const char* fontPath);
    inline float Pixels(float logicalPixels) { return logicalPixels * ImGui::GetFontSize() / 13.f; }
    bool BeginPanel(const char* title, ImGuiWindowFlags flags = 0);
    bool ToolbarTab(const char* label, bool active, ImVec2 size = {});
    inline constexpr ImU32 OverBudgetColor = IM_COL32(255, 90, 80, 255);
    inline constexpr ImU32 EnabledColor = IM_COL32(102, 230, 140, 255);
    inline constexpr ImU32 AxisColors[] = {IM_COL32(239, 86, 110, 255), IM_COL32(156, 203, 84, 255),
                                          IM_COL32(88, 161, 245, 255)};

    // Equal-width buttons. Supply a minimum label width to wrap long rows.
    struct ButtonRow
    {
        explicit ButtonRow(int count, float minLabelWidth = 0);
        bool Button(const char* label);

    private:
        int columns, column{};
        float gap, step;
    };

    bool ModeButtons(const char* label, int& selected, std::initializer_list<const char*> modes,
                     void (*tooltip)(int) = nullptr);
    void Property(const char* label);
    bool LightPower(const char* label, float& value);
} // namespace Editor::UI
