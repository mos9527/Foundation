#include "SystemFonts.hpp"
#include <SDL3/SDL.h>
#include <algorithm>
#include <climits>
#include <cstring>
#include <imgui_internal.h>
#include <memory>

// Check system faces with the same parser as ImGui before handing them to the atlas.
// ImGui asserts on unsupported outlines and invalid collection indices in debug builds.
#define STBRP_STATIC
#define STB_RECT_PACK_IMPLEMENTATION
#include <imstb_rectpack.h>
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include <imstb_truetype.h>

namespace Editor::UI::SystemFonts
{
    namespace
    {
        struct Locale
        {
            std::string_view language;
            std::u32string_view sample;
        };
        constexpr Locale simplified{"zh-cn", U"中汉"};
        constexpr Locale traditional{"zh-tw", U"中漢"};
        constexpr Locale japanese{"ja", U"日あア"};
        constexpr Locale korean{"ko", U"한글"};

        const Locale* PreferredLocale()
        {
            std::unique_ptr<SDL_Locale*, decltype(&SDL_free)> list(SDL_GetPreferredLocales(nullptr), SDL_free);
            for (auto p = list.get(); p && *p; ++p)
            {
                const auto& locale = **p;
                if (!locale.language)
                    continue;
                // SDL on macOS splits zh-Hant-TW into language "zh-Hant" and country "TW".
                if (SDL_strcasecmp(locale.language, "zh-Hant") == 0)
                    return &traditional;
                if (SDL_strcasecmp(locale.language, "zh-Hans") == 0)
                    return &simplified;
                if (SDL_strcasecmp(locale.language, "zh") == 0)
                {
                    for (auto region : {"TW", "HK", "MO", "Hant"})
                        if (locale.country && SDL_strcasecmp(locale.country, region) == 0)
                            return &traditional;
                    return &simplified;
                }
                if (SDL_strcasecmp(locale.language, "ja") == 0)
                    return &japanese;
                if (SDL_strcasecmp(locale.language, "ko") == 0)
                    return &korean;
            }
            return nullptr;
        }
    } // namespace

    void AddFallbacks(ImFont& font, const ImWchar* icons)
    {
        // The first matching source wins for shared Han characters. A single pan-CJK
        // face may cover all the samples, including on a non-CJK desktop.
        auto add = [&](const Locale& locale)
        {
            if (!std::ranges::all_of(locale.sample, [&](char32_t c) { return font.IsGlyphInFont(ImWchar(c)); }))
                FindFont({font, icons, locale.language, locale.sample});
        };
        auto preferred = PreferredLocale();
        if (preferred)
            add(*preferred);
        for (auto locale : {&simplified, &traditional, &japanese, &korean})
            if (locale != preferred)
                add(*locale);
    }

    bool Request::MergeFile(const char* path, int face, const char* postScriptName) const
    {
        size_t size = 0;
        std::unique_ptr<void, decltype(&ImGui::MemFree)> data(ImFileLoadToMemory(path, "rb", &size), ImGui::MemFree);
        if (!data || size <= 100 || size > INT_MAX || face < 0)
            return false;
        auto bytes = static_cast<const unsigned char*>(data.get());
        const int count = stbtt_GetNumberOfFonts(bytes);
        if (face >= count || size_t(count) > (size - 12) / 4)
            return false;
        const int end = postScriptName ? count : face + 1;
        for (int i = face; i < end; ++i)
        {
            int offset = stbtt_GetFontOffsetForIndex(bytes, i);
            stbtt_fontinfo info{};
            if (offset < 0 || size_t(offset) > size - 12 || !stbtt_InitFont(&info, bytes, offset))
                continue;
            // Core Text identifies a face in a collection by PostScript name.
            if (postScriptName && count > 1)
            {
                int length = 0;
                // OpenType name ID 6, Windows Unicode BMP or full Unicode, en-US.
                const char* name = stbtt_GetFontNameString(&info, &length, 3, 1, 0x409, 6);
                if (!name)
                    name = stbtt_GetFontNameString(&info, &length, 3, 10, 0x409, 6);
                if (!name || !stbtt_CompareUTF8toUTF16_bigendian(postScriptName, int(strlen(postScriptName)),
                                                               name, length))
                    continue;
            }
            if (!std::ranges::all_of(sample, [&](char32_t c) { return stbtt_FindGlyphIndex(&info, int(c)) != 0; }))
                continue;

            ImFontConfig config;
            config.MergeMode = true;
            config.DstFont = &font;
            config.GlyphExcludeRanges = icons;
            config.FontNo = i;
            std::string_view file(path);
            ImFormatString(config.Name, sizeof(config.Name), "%s", file.substr(file.find_last_of("/\\") + 1).data());
            return font.OwnerAtlas->AddFontFromMemoryTTF(data.release(), int(size), 0.f, &config) != nullptr;
        }
        return false;
    }
} // namespace Editor::UI::SystemFonts
