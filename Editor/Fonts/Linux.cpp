#include "SystemFonts.hpp"
#ifdef EDITOR_HAS_FONTCONFIG
#include <fontconfig/fontconfig.h>
#include <memory>
#endif

namespace Editor::UI::SystemFonts
{
    bool FindFont(const Request& request)
    {
#ifdef EDITOR_HAS_FONTCONFIG
        std::unique_ptr<FcPattern, decltype(&FcPatternDestroy)> pattern(FcPatternCreate(), FcPatternDestroy);
        std::unique_ptr<FcCharSet, decltype(&FcCharSetDestroy)> sample(FcCharSetCreate(), FcCharSetDestroy);
        if (!pattern || !sample)
            return false;
        for (auto c : request.sample)
            FcCharSetAddChar(sample.get(), c);
        FcPatternAddString(pattern.get(), FC_FAMILY, reinterpret_cast<const FcChar8*>("sans-serif"));
        FcPatternAddString(pattern.get(), FC_LANG, reinterpret_cast<const FcChar8*>(request.language.data()));
        FcPatternAddCharSet(pattern.get(), FC_CHARSET, sample.get());
        FcPatternAddInteger(pattern.get(), FC_WEIGHT, FC_WEIGHT_REGULAR);
        FcPatternAddBool(pattern.get(), FC_SCALABLE, FcTrue);
        if (!FcConfigSubstitute(nullptr, pattern.get(), FcMatchPattern))
            return false;
        FcDefaultSubstitute(pattern.get());
        FcResult result;
        std::unique_ptr<FcFontSet, decltype(&FcFontSetDestroy)> fonts(
            FcFontSort(nullptr, pattern.get(), FcFalse, nullptr, &result), FcFontSetDestroy);
        if (!fonts)
            return false;
        for (int i = 0; i < fonts->nfont; ++i)
        {
            auto font = fonts->fonts[i];
            FcChar8* path;
            FcCharSet* chars;
            FcBool scalable;
            int face;
            if (FcPatternGetBool(font, FC_SCALABLE, 0, &scalable) != FcResultMatch || !scalable ||
                FcPatternGetCharSet(font, FC_CHARSET, 0, &chars) != FcResultMatch ||
                !FcCharSetIsSubset(sample.get(), chars) ||
                FcPatternGetString(font, FC_FILE, 0, &path) != FcResultMatch ||
                FcPatternGetInteger(font, FC_INDEX, 0, &face) != FcResultMatch)
                continue;
            // Fontconfig encodes a named variation instance in the high bits.
            if (request.MergeFile(reinterpret_cast<const char*>(path), face & 0xffff))
                return true;
        }
#endif
        return false;
    }
} // namespace Editor::UI::SystemFonts
