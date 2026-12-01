#include <Fonts/PlexSansIcon.h>
#include <imgui_internal.h>
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    namespace
    {
        struct AxisTip
        {
            float3 direction;
            ImVec2 point;
            float depth;
            int axis, sign;
        };

        bool Orientation(CameraView& view, SceneData const& scene, int selected, ImVec2 corner, float side)
        {
            auto& io = ImGui::GetIO();
            auto* draw = ImGui::GetWindowDrawList();
            ImVec2 center{corner.x + side * .5f, corner.y + side * .5f};
            ImGui::SetCursorScreenPos(corner);
            bool clicked = ImGui::InvisibleButton("Orbit axes", {side, side});
            if (ImGui::IsItemActivated())
                view.SetOrbitSelection(scene, selected);
            bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
            draw->AddCircleFilled(center, side * .5f,
                                  ImGui::GetColorU32(ImGuiCol_FrameBg, hovered || active ? .9f : .65f));
            AxisTip tips[6];
            for (int axis = 0; axis < 3; ++axis)
                for (int end = 0; end < 2; ++end)
                {
                    int sign = end ? 1 : -1;
                    float3 direction(0);
                    direction[axis] = float(sign);
                    float3 local = mat3(view.ubo.view) * direction;
                    tips[2 * axis + end] = {direction,
                                            {center.x + local.x * side * .335f, center.y - local.y * side * .335f},
                                            local.z,
                                            axis,
                                            sign};
                }
            std::sort(std::begin(tips), std::end(tips), [](auto& a, auto& b) { return a.depth < b.depth; });
            constexpr ImU32 colors[] = {IM_COL32(239, 86, 110, 255), IM_COL32(156, 203, 84, 255),
                                        IM_COL32(88, 161, 245, 255)};
            constexpr char const* labels[] = {"X", "Y", "Z"};
            float radius = side * .112f;
            AxisTip const* hit = nullptr;
            for (auto const& tip : tips)
                if (hovered && ImLengthSqr(io.MousePos - tip.point) <= radius * radius)
                    hit = &tip;
            for (auto const& tip : tips)
            {
                auto ink = colors[tip.axis];
                if (tip.sign > 0)
                    draw->AddLine(center, tip.point, ink, UI::Pixels(2));
            }
            for (auto const& tip : tips)
            {
                auto ink = colors[tip.axis];
                draw->AddCircleFilled(tip.point, radius, tip.sign > 0 ? ink : IM_COL32(43, 47, 53, 255));
                draw->AddCircle(tip.point, radius, &tip == hit ? ImGui::GetColorU32(ImGuiCol_Text) : ink, 0,
                                UI::Pixels(1.5f));
                if (tip.sign > 0)
                {
                    auto label = labels[tip.axis];
                    auto size = ImGui::CalcTextSize(label);
                    draw->AddText(tip.point - size * .5f, IM_COL32(22, 29, 35, 255), label);
                }
            }
            if (active && ImGui::IsMouseDragging(0) && (io.MouseDelta.x || io.MouseDelta.y))
            {
                view.BeginNavigation(scene);
                view.Orbit(io.MouseDelta, false);
            }
            else if (hit)
            {
                // When looking straight down an axis, its two tips overlap. Click again to reverse.
                bool reverse =
                    hit->depth > .9999f && view.ubo.cameraProjection == to_integer(CameraProjection::Orthographic);
                float3 back = reverse ? -hit->direction : hit->direction;
                ImGui::SetItemTooltip("View from %c%s | Drag to orbit", back[hit->axis] > 0 ? '+' : '-',
                                      labels[hit->axis]);
                if (clicked && !ImGui::IsMouseDragPastThreshold(0))
                {
                    view.BeginNavigation(scene);
                    float3 up = hit->axis == 1 ? float3(0, 0, -back.y) : float3(0, 1, 0);
                    view.rotation = quatLookAtRH(-back, up);
                    view.SetProjection(int(CameraProjection::Orthographic));
                    view.reset = true;
                }
            }
            else
                ImGui::SetItemTooltip("Drag to orbit");
            return hovered || active || ImGui::IsItemDeactivated();
        }
    } // namespace

    bool Workspace::DrawNavigation(int index, ImVec2 origin, ImVec2 size)
    {
        auto& v = views.at(index);
        int count = v.pipeline == Pipeline::Realtime ? 3 : 4;
        float margin = UI::Pixels(7), side = UI::Pixels(74), button = UI::Pixels(23), gap = UI::Pixels(2);
        bool vertical = size.y >= side + (button + gap) * count + 3 * margin;
        if (size.x < 2 * margin + (vertical ? side : count * (button + gap)) || size.y < side + button + 3 * margin)
            return false;

        auto resume = ImGui::GetCursorScreenPos();
        ImVec2 corner{origin.x + size.x - side - margin, origin.y + margin};
        bool capture = Orientation(v, *scene, selected, corner, side);
        if (ImGui::IsItemActivated())
            Focus(index);
        float right = origin.x + size.x - margin;
        ImVec2 pos{right - (vertical ? button : count * (button + gap) - gap), corner.y + side + margin};
        auto control = [&](char const* label, bool selected = false)
        {
            ImGui::SetCursorScreenPos(pos);
            ImGui::PushStyleColor(ImGuiCol_Button,
                                  ImGui::GetStyleColorVec4(selected ? ImGuiCol_HeaderActive : ImGuiCol_FrameBg));
            bool clicked = ImGui::Button(label, {button, button});
            ImGui::PopStyleColor();
            if (ImGui::IsItemActivated())
                Focus(index);
            capture |= ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) || ImGui::IsItemActive() ||
                ImGui::IsItemDeactivated();
            (vertical ? pos.y : pos.x) += button + gap;
            return clicked;
        };
        auto& io = ImGui::GetIO();
        bool clicked = control(PSI_ZOOM_IN "##Zoom");
        ImGui::SetItemTooltip("Click to zoom in or drag up and down to adjust");
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0) && io.MouseDelta.y)
        {
            v.BeginNavigation(*scene);
            v.Zoom(-io.MouseDelta.y / UI::Pixels(12));
        }
        else if (clicked && !ImGui::IsMouseDragPastThreshold(0))
        {
            v.BeginNavigation(*scene);
            v.Zoom(1);
        }

        control(PSI_MOVE "##Pan");
        ImGui::SetItemTooltip("Drag to pan");
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0) && (io.MouseDelta.x || io.MouseDelta.y))
        {
            v.BeginNavigation(*scene);
            v.Pan(io.MouseDelta, size.y);
        }

        ImGui::BeginDisabled(scene->cameras.empty());
        if (control(PSI_CAMERA "##SceneCamera", v.sceneCamera >= 0))
        {
            int camera = v.lastSceneCamera;
            if (camera < 0 || camera >= int(scene->cameras.size()))
            {
                camera = 0;
                for (int i = 0; i < int(scene->cameras.size()); ++i)
                    if (scene->cameras[i].node == selected)
                        camera = i;
            }
            v.BindCamera(v.sceneCamera >= 0 ? -1 : camera);
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s",
                              scene->cameras.empty()   ? "Create a camera in Hierarchy > Add > Camera"
                                  : v.sceneCamera >= 0 ? "Return to editor camera"
                                                       : "Look through scene camera");

        if (v.pipeline == Pipeline::Realtime)
        {
            ImGui::SetCursorScreenPos(resume);
            return capture;
        }
        bool ortho = v.ubo.cameraProjection == to_integer(CameraProjection::Orthographic);
        if (control("##Projection", ortho))
        {
            v.BeginNavigation(*scene);
            v.SetProjection(int(ortho ? CameraProjection::Perspective : CameraProjection::Orthographic));
        }
        ImGui::SetItemTooltip("%s", ortho ? "Switch to perspective" : "Switch to orthographic");
        auto* draw = ImGui::GetWindowDrawList();
        auto min = ImGui::GetItemRectMin();
        auto point = [&](float u, float t)
        {
            float half = ortho ? .3f : .18f + t * .17f;
            return ImVec2(min.x + button * (.5f + u * half), min.y + button * (.24f + t * .52f));
        };
        auto ink = ImGui::GetColorU32(ImGuiCol_Text);
        for (float line : {-1.f, 0.f, 1.f})
        {
            draw->AddLine(point(line, 0), point(line, 1), ink, UI::Pixels(1.2f));
            float t = (line + 1) * .5f;
            draw->AddLine(point(-1, t), point(1, t), ink, UI::Pixels(1.2f));
        }
        ImGui::SetCursorScreenPos(resume);
        return capture;
    }
} // namespace Editor
