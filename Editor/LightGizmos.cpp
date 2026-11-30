#include <RenderCore/ImmediateContext.hpp>
#include "Shaders/CameraProjection.h"
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    void Workspace::LoadLightIcons()
    {
        auto load = [&](uint32_t type, char const* path)
        {
            FTexture source(GLOBAL_ALLOC);
            LoadRGBA8(source, app->ResolveRelativePathBase(path), false);
            RHITextureDesc desc{.usage = RHITextureUsageBits::SampledImage | RHITextureUsageBits::TransferDestination,
                                .extent = {source.GetWidth(), source.GetHeight(), 1},
                                .format = RHIResourceFormat::R8G8B8A8Unorm};
            auto& icon = lightIcons[type];
            icon.texture = ImmediateCreateTexture(device.Get(), desc, source.bytes.data(), source.bytes.size(),
                                                  RHITextureLayout::ShaderReadOnly);
            icon.view =
                icon.texture->CreateTextureView({.format = desc.format, .range = RHITextureSubresourceRange::Create()});
            icon.image = ImGui_ImplFoundation_AddImage(icon.view.Get());
        };
        load(kGSLightTypeDirectional, "Data/Icons/LightDirectional.png");
        load(kGSLightTypePoint, "Data/Icons/LightPoint.png");
        load(kGSLightTypeSpot, "Data/Icons/LightSpot.png");
        load(kGSLightTypeDisk, "Data/Icons/LightAreaDisk.png");
        load(kGSLightTypeRect, "Data/Icons/LightAreaRect.png");
    }

    int Workspace::DrawLightGizmos(CameraView const& view, ImVec2 origin, ImVec2 size, bool hovered)
    {
        auto* draw = ImGui::GetWindowDrawList();
        const auto projection = view.ubo.cameraProjection;
        auto project = [&](float3 world, ImVec2& point)
        {
            float4 p = view.ubo.view * float4(world, 1);
            float2 ndc;
            if (projection)
            {
                if (length(float3(p)) <= view.ubo.zNear)
                    return false;
                ndc =
                    ProjectLensDirection(normalize(float3(p)), projection, view.ubo.cameraTanHalfFov, size.x / size.y);
            }
            else
            {
                auto q = view.ubo.proj * p;
                if (q.w <= view.ubo.zNear)
                    return false;
                ndc = float2(q) / q.w;
            }
            point = {origin.x + (.5f + .5f * ndc.x) * size.x, origin.y + (.5f - .5f * ndc.y) * size.y};
            return true;
        };

        float closest = FLT_MAX;
        int hit = -1;
        for (auto const& entry : scene->lights)
        {
            auto const& n = scene->nodes[entry.node];
            if (!n.visible)
                continue;
            auto const& light = entry.light;
            auto type = light.flags & kGSLightTypeMask;
            if (type >= lightIcons.size() || !lightIcons[type].image)
                continue;
            auto center = float3(n.world[3]);
            ImVec2 screen;
            if (!project(center, screen))
                continue;
            auto color = ImGui::GetColorU32(entry.node == selected ? ImGuiCol_CheckMark : ImGuiCol_Text);
            auto line = [&](float3 a, float3 b)
            {
                ImVec2 p, q;
                if (project(a, p) && project(b, q) &&
                    (projection != uint32_t(CameraProjection::Panoramic) || std::abs(p.x - q.x) < size.x * .5f))
                    draw->AddLine(p, q, color);
            };
            auto ring = [&](float3 pos, float3 u, float3 v)
            {
                float3 prev = pos + u;
                for (int i = 1; i <= 32; ++i)
                {
                    float phi = two_pi<float>() * i / 32;
                    float3 next = pos + std::cos(phi) * u + std::sin(phi) * v;
                    line(prev, next);
                    prev = next;
                }
            };
            float3 x = float3(n.world[0]), y = float3(n.world[1]), z = -normalize(float3(n.world[2]));
            if (type == kGSLightTypePoint)
                ring(center, float3(view.ubo.inverseView[0]) * light.params.x,
                     float3(view.ubo.inverseView[1]) * light.params.x);
            else if (type == kGSLightTypeSpot)
            {
                auto tip = center + z * .7f;
                float radius = .7f * std::tan(std::acos(std::clamp(light.params.z, .05f, 1.f)));
                x = normalize(x) * radius;
                y = normalize(y) * radius;
                ring(tip, x, y);
                for (auto offset : {x, -x, y, -y})
                    line(center, tip + offset);
            }
            else
            {
                x *= light.params.x;
                y *= light.params.y;
                if (type == kGSLightTypeDisk)
                    ring(center, x, y);
                if (type == kGSLightTypeRect)
                {
                    line(center - x - y, center + x - y);
                    line(center + x - y, center + x + y);
                    line(center + x + y, center - x + y);
                    line(center - x + y, center - x - y);
                }
                line(center, center + z * .7f);
            }
            const float r = UI::Pixels(18);
            float3 rgb = max(light.color, float3(0));
            float peak = std::max({rgb.x, rgb.y, rgb.z});
            rgb = peak > 0 ? rgb / peak : float3(1);
            ImU32 tint = ImGui::GetColorU32(ImVec4(rgb.x, rgb.y, rgb.z, entry.node == selected ? 1.f : .85f));
            draw->AddImage(lightIcons[type].image, {screen.x - r, screen.y - r}, {screen.x + r, screen.y + r}, {0, 0},
                           {1, 1}, tint);
            if (entry.node == selected)
                draw->AddText({screen.x + r + UI::Pixels(3), screen.y - ImGui::GetTextLineHeight() * .5f}, color,
                              n.name.c_str());
            auto mouse = ImGui::GetIO().MousePos;
            float dx = mouse.x - screen.x, dy = mouse.y - screen.y;
            float depth = distance(center, float3(view.ubo.camPosition));
            if (hovered && std::abs(dx) <= r && std::abs(dy) <= r && depth < closest)
            {
                hit = entry.node;
                closest = depth;
            }
        }
        if (hit >= 0)
            ImGui::SetTooltip("%s", scene->nodes[hit].name.c_str());
        return hit;
    }
} // namespace Editor
