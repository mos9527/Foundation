#include "SystemFonts.hpp"
#include <CoreText/CoreText.h>
#include <limits.h>

namespace Editor::UI::SystemFonts
{
    static bool TryFace(const Request& request, CFStringRef name)
    {
        auto font = CTFontCreateWithNameAndOptions(name, 13, nullptr, kCTFontOptionsPreventAutoActivation);
        if (!font)
            return false;
        // Core Text may silently substitute another font when the name isn't installed.
        auto actual = CTFontCopyPostScriptName(font);
        auto url = static_cast<CFURLRef>(CTFontCopyAttribute(font, kCTFontURLAttribute));
        CFRelease(font);
        char path[PATH_MAX], postScriptName[128];
        bool loaded = actual && CFEqual(actual, name) && url &&
                      CFURLGetFileSystemRepresentation(url, true, reinterpret_cast<UInt8*>(path), sizeof(path)) &&
                      CFStringGetCString(actual, postScriptName, sizeof(postScriptName), kCFStringEncodingUTF8) &&
                      request.MergeFile(path, 0, postScriptName);
        if (url)
            CFRelease(url);
        if (actual)
            CFRelease(actual);
        return loaded;
    }

    bool FindFont(const Request& request)
    {
        auto tryFaces = [&](std::initializer_list<CFStringRef> names)
        {
            for (auto name : names)
                if (TryFace(request, name))
                    return true;
            return false;
        };
        if (request.language == "zh-tw")
            return tryFaces({CFSTR("PingFangTC-Regular"), CFSTR("PingFangHK-Regular"), CFSTR("NotoSansCJKtc-Regular"),
                             CFSTR("STHeitiTC-Medium")});
        if (request.language == "ja")
            return tryFaces({CFSTR("HiraginoSans-W4"), CFSTR("HiraKakuProN-W3"), CFSTR("NotoSansCJKjp-Regular"),
                             CFSTR("YuGothic-Regular")});
        if (request.language == "ko")
            return tryFaces({CFSTR("AppleSDGothicNeo-Regular"), CFSTR("NotoSansCJKkr-Regular"), CFSTR("AppleGothic")});
        return tryFaces({CFSTR("PingFangSC-Regular"), CFSTR("NotoSansCJKsc-Regular"), CFSTR("STHeitiSC-Medium"),
                         CFSTR("HiraginoSansGB-W4")});
    }
} // namespace Editor::UI::SystemFonts
