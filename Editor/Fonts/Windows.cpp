#include "SystemFonts.hpp"
#include <SDL3/SDL_stdinc.h>
#include <string>
#include <windows.h>
#include <dwrite.h>
#include <wrl/client.h>

namespace Editor::UI::SystemFonts
{
    using Microsoft::WRL::ComPtr;

    static bool TryFamily(const Request& request, IDWriteFontCollection* fonts, const wchar_t* name)
    {
        UINT32 index;
        BOOL exists;
        ComPtr<IDWriteFontFamily> family;
        ComPtr<IDWriteFont> font;
        ComPtr<IDWriteFontFace> face;
        if (FAILED(fonts->FindFamilyName(name, &index, &exists)) || !exists ||
            FAILED(fonts->GetFontFamily(index, &family)) ||
            FAILED(family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                DWRITE_FONT_STYLE_NORMAL, &font)) ||
            FAILED(font->CreateFontFace(&face)))
            return false;

        // Keep DirectWrite's face index, e.g. YaHei and YaHei UI share one TTC.
        UINT32 count = 1, keySize, length;
        const void* key;
        ComPtr<IDWriteFontFile> file;
        ComPtr<IDWriteFontFileLoader> loader;
        ComPtr<IDWriteLocalFontFileLoader> local;
        if (FAILED(face->GetFiles(&count, file.GetAddressOf())) || count != 1 ||
            FAILED(file->GetReferenceKey(&key, &keySize)) || FAILED(file->GetLoader(&loader)) ||
            FAILED(loader.As(&local)) || FAILED(local->GetFilePathLengthFromKey(key, keySize, &length)))
            return false;
        std::wstring path(length + 1, L'\0');
        if (FAILED(local->GetFilePathFromKey(key, keySize, path.data(), length + 1)))
            return false;
        char* utf8 = SDL_iconv_wchar_utf8(path.c_str());
        bool loaded = utf8 && request.MergeFile(utf8, int(face->GetIndex()));
        SDL_free(utf8);
        return loaded;
    }

    bool FindFont(const Request& request)
    {
        ComPtr<IDWriteFactory> factory;
        ComPtr<IDWriteFontCollection> fonts;
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(factory.GetAddressOf()))) ||
            FAILED(factory->GetSystemFontCollection(&fonts)))
            return false;
        auto tryFamilies = [&](std::initializer_list<const wchar_t*> names)
        {
            for (auto name : names)
                if (TryFamily(request, fonts.Get(), name))
                    return true;
            return false;
        };
        if (request.language == "zh-tw")
            return tryFamilies({L"Microsoft JhengHei UI", L"Microsoft JhengHei", L"Noto Sans CJK TC", L"MingLiU"});
        if (request.language == "ja")
            return tryFamilies({L"Yu Gothic UI", L"Yu Gothic", L"Meiryo", L"Noto Sans CJK JP", L"MS Gothic"});
        if (request.language == "ko")
            return tryFamilies({L"Malgun Gothic", L"Noto Sans CJK KR", L"Gulim", L"Batang"});
        return tryFamilies({L"Microsoft YaHei UI", L"Microsoft YaHei", L"Noto Sans CJK SC", L"Noto Sans SC", L"SimSun"});
    }
} // namespace Editor::UI::SystemFonts
