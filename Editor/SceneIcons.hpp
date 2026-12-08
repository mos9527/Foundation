#pragma once
#include <Bindings/ImGui.hpp>

namespace Editor
{
    // Cells in Data/Icons/SceneIcons.png, in reading order.
    enum class SceneIcon
    {
        Mesh,
        Camera,
        Joint,
        Empty,
        OpenGroup,
        ClosedGroup,
        Directional,
        Point,
        Spot,
        Disk,
        Rect,
        Curve,
        Probe,
        Cloud // Font glyph
    };

    constexpr SceneIcon lightSceneIcons[] = {SceneIcon::Point, SceneIcon::Directional, SceneIcon::Point,
                                             SceneIcon::Spot,  SceneIcon::Disk,        SceneIcon::Rect};

    struct SceneIconAtlas
    {
        RHIDeviceScopedHandle<RHITexture> texture;
        RHITextureScopedHandle<RHITextureView> view;
        ImTextureID image{};

        void Load(RHIDevice* device, StringView path);
        static ImVec4 UV(SceneIcon icon, float pixelHeight);
        void Draw(SceneIcon icon, ImVec2 min, ImVec2 max, ImU32 tint) const;
        void Reset();
    };
} // namespace Editor
