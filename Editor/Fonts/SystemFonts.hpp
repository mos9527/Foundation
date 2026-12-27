#pragma once
#include <imgui.h>
#include <string_view>

namespace Editor::UI::SystemFonts
{
    void AddFallbacks(ImFont& font, const ImWchar* icons);

    struct Request
    {
        ImFont& font;
        const ImWchar* icons;
        std::string_view language;
        std::u32string_view sample;

        bool MergeFile(const char* path, int face, const char* postScriptName = nullptr) const;
    };

    // Implemented by the desktop platform selected in Editor/CMakeLists.txt.
    bool FindFont(const Request& request);
} // namespace Editor::UI::SystemFonts
