#include <Asset/Importer/Texture.hpp>
#include "SceneIcons.hpp"
#include <Fonts/PlexSansIcon.h>
#include <RenderCore/ImmediateContext.hpp>

namespace Editor
{
    namespace
    {
        constexpr int spriteSize = 128, smallSize = 28, gutter = 2;
        constexpr int stride = spriteSize + 2 * gutter, smallStride = smallSize + 2 * gutter;
        constexpr int columns = 4, rows = 3, width = columns * stride, smallRowY = rows * stride;
        constexpr int height = smallRowY + smallStride;
    } // namespace

    void SceneIconAtlas::Load(RHIDevice* device, StringView path)
    {
        FTexture source(GLOBAL_ALLOC);
        LoadRGBA8(source, path, false);
        CHECK(source.GetWidth() == width && source.GetHeight() == height);
        RHITextureDesc desc{.usage = RHITextureUsageBits::SampledImage | RHITextureUsageBits::TransferDestination,
                            .extent = {source.GetWidth(), source.GetHeight(), 1},
                            .format = RHIResourceFormat::R8G8B8A8Unorm};
        texture = Foundation::RenderCore::ImmediateCreateTexture(device, desc, source.bytes.data(), source.bytes.size(),
                                                                 RHITextureLayout::ShaderReadOnly);
        view = texture->CreateTextureView({.format = desc.format, .range = RHITextureSubresourceRange::Create()});
        image = ImGui_ImplFoundation_AddImage(view.Get());
    }

    ImVec4 SceneIconAtlas::UV(SceneIcon icon, float pixelHeight)
    {
        int col = int(icon) % columns, row = int(icon) / columns;
        int x = col * stride + gutter, y = row * stride + gutter, size = spriteSize;
        if (pixelHeight <= smallSize)
        {
            // The strip beneath the full-size cells holds the prefiltered hierarchy icons.
            x = int(icon) * smallStride + gutter;
            y = smallRowY + gutter;
            size = smallSize;
        }
        return {float(x) / width, float(y) / height, float(x + size) / width, float(y + size) / height};
    }

    void SceneIconAtlas::Draw(SceneIcon icon, ImVec2 min, ImVec2 max, ImU32 tint) const
    {
        if (icon == SceneIcon::Probe)
        {
            auto* draw = ImGui::GetWindowDrawList();
            float side = max.x - min.x;
            for (float y : {.25f, .75f})
                for (float x : {.25f, .75f})
                    draw->AddCircleFilled({min.x + side * x, min.y + side * y}, side * .14f, tint, 10);
            return;
        }
        if (icon == SceneIcon::Cloud)
        {
            ImGui::GetWindowDrawList()->AddText(min, tint, PSI_CLOUD);
            return;
        }
        auto uv = UV(icon, (max.y - min.y) * ImGui::GetIO().DisplayFramebufferScale.y);
        ImGui::GetWindowDrawList()->AddImage(image, min, max, {uv.x, uv.y}, {uv.z, uv.w}, tint);
    }

    void SceneIconAtlas::Reset()
    {
        if (image)
            ImGui_ImplFoundation_RemoveImage(image);
        image = {};
        view.Reset();
        texture.Reset();
    }
} // namespace Editor
