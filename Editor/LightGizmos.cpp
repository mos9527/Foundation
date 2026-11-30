#include <Fonts/PlexSansIcon.h>
#include "Shaders/CameraProjection.h"
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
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
            float r = UI::Pixels(9);
            draw->AddCircleFilled(screen, r, ImGui::GetColorU32(ImGuiCol_WindowBg));
            draw->AddCircle(screen, r, color);
            const char* icon = type == kGSLightTypeDirectional ? PSI_SUN : PSI_BULLET;
            ImVec2 text = ImGui::CalcTextSize(icon);
            draw->AddText({screen.x - text.x / 2, screen.y - text.y / 2}, color, icon);
            if (entry.node == selected)
                draw->AddText({screen.x + r + 3, screen.y - text.y / 2}, color, n.name.c_str());
            auto mouse = ImGui::GetIO().MousePos;
            float dx = mouse.x - screen.x, dy = mouse.y - screen.y;
            float depth = distance(center, float3(view.ubo.camPosition));
            if (hovered && dx * dx + dy * dy <= r * r && depth < closest)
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
