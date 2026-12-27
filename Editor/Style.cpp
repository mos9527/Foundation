#include "Style.hpp"
#include "Fonts/SystemFonts.hpp"
#include <Fonts/PlexSansIcon.h>
#include <ImGuizmo.h>
#include <imgui_internal.h>

namespace Editor::UI
{
    namespace
    {
        ImVec4 Swatch(unsigned rgb, float alpha = 1.f)
        {
            return {float((rgb >> 16) & 255) / 255.f, float((rgb >> 8) & 255) / 255.f, float(rgb & 255) / 255.f, alpha};
        }
    } // namespace

    void Setup(const char* fontPath)
    {
        auto& io = ImGui::GetIO();
        auto& s = ImGui::GetStyle();
        // Body copy and icon glyphs share the same atlas at every monitor DPI.
        io.Fonts->Clear();
        ImFontConfig base;
        base.Flags = ImFontFlags_NoLoadError;
        auto* body = io.Fonts->AddFontFromFileTTF(fontPath, 13.f, &base);
        if (!body)
            body = io.Fonts->AddFontDefault();
        static constexpr ImWchar icons[] = {0xf000, 0xf2ff, 0};
        ImFontConfig merge;
        merge.MergeMode = true;
        io.Fonts->AddFontFromMemoryCompressedBase85TTF(kEmbedFontPlexSansIcon, 13.f, &merge, icons);
        SystemFonts::AddFallbacks(*body, icons);
        s.FontSizeBase = 13.f;
        s.WindowPadding = {10, 8};
        s.FramePadding = {6, 4};
        s.ItemSpacing = {6, 5};
        s.CellPadding = {5, 3};
        s.ItemInnerSpacing = {4, 3};
        s.IndentSpacing = 15;
        s.WindowRounding = s.ChildRounding = 0;
        s.FrameRounding = s.GrabRounding = s.TabRounding = 2;
        s.PopupRounding = 4;
        s.ScrollbarSize = 10;
        s.DockingSeparatorSize = 1;
        s.WindowBorderSize = s.ChildBorderSize = s.FrameBorderSize = s.TabBorderSize = 0;
        s.PopupBorderSize = 1;

        // sRGB swatches sampled from the approved workspace exports.
        const auto panel = Swatch(0x252a30), bar = Swatch(0x21252b), canvas = Swatch(0x181b1f);
        const auto field = Swatch(0x1c2025), raised = Swatch(0x2a3037), border = Swatch(0x393f47);
        const auto text = Swatch(0xe6eaed), muted = Swatch(0xb2bac3), selected = Swatch(0x44382d);
        const auto amber = Swatch(0xffb361), teal = Swatch(0x86c9c3), blue = Swatch(0x8ab5de);
        auto& c = s.Colors;
        c[ImGuiCol_Text] = text;
        c[ImGuiCol_TextDisabled] = muted;
        c[ImGuiCol_WindowBg] = c[ImGuiCol_PopupBg] = panel;
        c[ImGuiCol_ChildBg] = c[ImGuiCol_DockingEmptyBg] = canvas;
        c[ImGuiCol_MenuBarBg] = c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = c[ImGuiCol_TitleBgCollapsed] = bar;
        c[ImGuiCol_Border] = c[ImGuiCol_Separator] = c[ImGuiCol_TableBorderStrong] = c[ImGuiCol_TableBorderLight] =
            c[ImGuiCol_TreeLines] = border;
        c[ImGuiCol_FrameBg] = c[ImGuiCol_Button] = c[ImGuiCol_ScrollbarBg] = field;
        c[ImGuiCol_FrameBgHovered] = c[ImGuiCol_ButtonHovered] = c[ImGuiCol_HeaderHovered] = c[ImGuiCol_TabHovered] =
            border;
        c[ImGuiCol_FrameBgActive] = c[ImGuiCol_ButtonActive] = c[ImGuiCol_Header] = c[ImGuiCol_HeaderActive] =
            c[ImGuiCol_TextSelectedBg] = selected;
        c[ImGuiCol_Tab] = c[ImGuiCol_TabDimmed] = bar;
        c[ImGuiCol_TableHeaderBg] = c[ImGuiCol_TabSelected] = c[ImGuiCol_TabDimmedSelected] = raised;
        c[ImGuiCol_CheckMark] = c[ImGuiCol_NavCursor] = c[ImGuiCol_InputTextCursor] = c[ImGuiCol_SliderGrabActive] =
            c[ImGuiCol_DragDropTarget] = c[ImGuiCol_TabSelectedOverline] = c[ImGuiCol_TabDimmedSelectedOverline] =
                amber;
        c[ImGuiCol_TextLink] = blue;
        c[ImGuiCol_PlotLines] = teal;
        c[ImGuiCol_PlotLinesHovered] = c[ImGuiCol_PlotHistogram] = c[ImGuiCol_PlotHistogramHovered] = amber;
        c[ImGuiCol_SliderGrab] = c[ImGuiCol_ScrollbarGrab] = border;
        c[ImGuiCol_ScrollbarGrabHovered] = c[ImGuiCol_ScrollbarGrabActive] = muted;
        c[ImGuiCol_SeparatorHovered] = c[ImGuiCol_ResizeGripHovered] = muted;
        c[ImGuiCol_SeparatorActive] = c[ImGuiCol_ResizeGripActive] = amber;
        c[ImGuiCol_TableRowBgAlt] = bar;
        c[ImGuiCol_DockingPreview] = c[ImGuiCol_DragDropTargetBg] = amber;
        c[ImGuiCol_DockingPreview].w = c[ImGuiCol_DragDropTargetBg].w = .25f;
        c[ImGuiCol_BorderShadow].w = c[ImGuiCol_ResizeGrip].w = 0;
        c[ImGuiCol_UnsavedMarker] = amber;
        c[ImGuiCol_NavWindowingHighlight] = muted;
        c[ImGuiCol_ModalWindowDimBg] = c[ImGuiCol_NavWindowingDimBg] = canvas;
        c[ImGuiCol_ModalWindowDimBg].w = c[ImGuiCol_NavWindowingDimBg].w = .65f;

        auto& gizmo = ImGuizmo::GetStyle().Colors;
        gizmo[ImGuizmo::SELECTION] = c[ImGuiCol_CheckMark];
        gizmo[ImGuizmo::INACTIVE] = c[ImGuiCol_TextDisabled];
        gizmo[ImGuizmo::TEXT] = c[ImGuiCol_Text];
        gizmo[ImGuizmo::TEXT_SHADOW] = c[ImGuiCol_ChildBg];
    }


    bool LightPower(const char* label, float& value)
    {
        Property(label);
        return ImGui::DragFloat("##power", &value, .1f, 0.f, FLT_MAX, "%.3f", ImGuiSliderFlags_AlwaysClamp);
    }

    bool BeginPanel(const char* title, ImGuiWindowFlags flags)
    {
        ImGuiWindowClass wc;
        wc.DockNodeFlagsOverrideSet = ImGuiDockNodeFlags_AutoHideTabBar;
        ImGui::SetNextWindowClass(&wc);
        return ImGui::Begin(title, nullptr, flags | ImGuiWindowFlags_MenuBar);
    }

    bool ToolbarTab(const char* label, bool active, ImVec2 size)
    {
        auto bg = active ? ImGuiCol_TabSelected : ImGuiCol_MenuBarBg;
        ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(bg));
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(active ? ImGuiCol_Text : ImGuiCol_TextDisabled));
        bool clicked = ImGui::Button(label, size);
        ImGui::PopStyleColor(2);
        if (active)
        {
            auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddLine({a.x, b.y}, b, ImGui::GetColorU32(ImGuiCol_TabSelectedOverline),
                                                Pixels(2));
        }
        return clicked;
    }

    ButtonRow::ButtonRow(int count, float minLabelWidth) : columns(count), gap(std::floor(Pixels(2)))
    {
        const float available = ImGui::GetContentRegionAvail().x;
        if (minLabelWidth > 0)
        {
            float minimum = minLabelWidth + 2 * ImGui::GetStyle().FramePadding.x;
            columns = std::clamp(int((available + gap) / (minimum + gap)), 1, count);
        }
        step = (available + gap) / columns;
    }

    bool ButtonRow::Button(const char* label)
    {
        if (column)
            ImGui::SameLine(0, gap);
        float width = std::floor((column + 1) * step) - std::floor(column * step) - gap;
        column = (column + 1) % columns;
        return ImGui::Button(label, {std::max(1.f, width), 0});
    }

    bool ModeButtons(const char* label, int& selected, std::initializer_list<const char*> modes,
                     void (*tooltip)(int))
    {
        ImGui::PushID(label);
        ImGui::BeginGroup();
        ImGui::Text("%s%s", label, selected < 0 ? " (Custom)" : "");
        float widest = 0;
        for (const char* mode : modes)
            widest = std::max(widest, ImGui::CalcTextSize(mode).x);
        ButtonRow buttons(int(modes.size()), widest);
        bool changed = false;
        int i = 0;
        for (const char* mode : modes)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(i == selected ? ImGuiCol_HeaderActive : ImGuiCol_FrameBg));
            if (buttons.Button(mode) && i != selected)
            {
                selected = i;
                changed = true;
            }
            ImGui::PopStyleColor();
            if (tooltip)
                tooltip(i);
            ++i;
        }
        ImGui::EndGroup();
        ImGui::PopID();
        return changed;
    }

    void Property(const char* label)
    {
        const float width = ImGui::GetContentRegionAvail().x;
        float x = ImGui::GetCursorPosX();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", label);
        ImGui::SameLine(x + width * .44f);
        ImGui::SetNextItemWidth(-1);
    }
} // namespace Editor::UI
