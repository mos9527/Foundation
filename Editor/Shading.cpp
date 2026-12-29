#include "Style.hpp"
#include "View.hpp"
#include <Fonts/PlexSansIcon.h>
#include <Renderer/Shaders/MaterialBins.h>

namespace Editor
{
    namespace
    {
        enum class Glyph { Gloss, Stripes, Grid, Half, Facets, Sun, Dots, Cells, Triangle, Rings, Layers };
        struct DebugGroup
        {
            const char* name;
            Glyph glyph;
            Display entries[5]{};
            size_t count;

            constexpr DebugGroup(const char* label, Glyph icon, std::initializer_list<Display> modes)
                : name(label), glyph(icon), count(modes.size())
            {
                std::copy(modes.begin(), modes.end(), entries);
            }
            constexpr Span<const Display> Modes() const { return {entries, count}; }

            bool Available(const CameraView& view) const
            {
                return std::ranges::any_of(Modes(), [&](Display mode) { return view.Supports(mode); });
            }
            bool Active(const CameraView& view) const
            {
                return std::ranges::find(Modes(), view.display) != Modes().end();
            }
        };

        constexpr DebugGroup groups[] = {
            {"Rendered", Glyph::Gloss, {Display::Rendered}},
            {"Surface", Glyph::Half, {Display::Normals, Display::BaseColor, Display::Position, Display::Matcap}},
            {"Geometry", Glyph::Facets, {Display::Meshlet, Display::Overdraw, Display::MotionVectors}},
            {"Lighting", Glyph::Sun, {Display::Diffuse, Display::Specular, Display::LightTiles,
                                      Display::RTDirect, Display::RTVisibility}},
            {"NEE-AT", Glyph::Dots, {Display::NEEATCoverage, Display::NEEATLight, Display::NEEATShare}},
            {"SHARC", Glyph::Cells, {Display::SHARCGrid, Display::SHARCOccupancy, Display::SHARCRadiance}},
            {"Visibility Buffer", Glyph::Triangle, {Display::VisibilityBuffer}},
            {"DIRECT denoiser", Glyph::Rings, {Display::DirectDenoiser}},
            {"Texture LOD", Glyph::Layers, {Display::TextureLOD}},
        };
        static_assert([] {
            int counts[int(Display::Count)]{};
            for (const auto& group : groups)
                for (Display mode : group.Modes())
                    ++counts[int(mode)];
            for (int count : counts)
                if (count != 1) return false;
            return true;
        }());

        bool GroupMenu(CameraView& view, const DebugGroup& group)
        {
            switch (group.entries[0])
            {
            case Display::VisibilityBuffer: return VisibilityMenu(view);
            case Display::DirectDenoiser: return DirectMenu(view);
            case Display::TextureLOD:
                for (uint32_t i = 0; i < std::size(mipViews); ++i)
                {
                    bool active = view.display == Display::TextureLOD && view.ubo.textureMipDebug == i;
                    if (ImGui::MenuItem(mipViews[i], nullptr, active) && !active)
                    {
                        view.SetDisplay(Display::TextureLOD);
                        view.ubo.textureMipDebug = i;
                        view.reset = true;
                        return true;
                    }
                }
                return false;
            default:
                for (auto mode : group.Modes())
                {
                    if (!view.Supports(mode))
                        continue;
                    const auto& output = outputs[int(mode)];
                    if (ImGui::MenuItem(output.name, nullptr, view.display == mode) && view.display != mode)
                    {
                        view.SetDisplay(mode);
                        return true;
                    }
                    if (output.hint)
                        ImGui::SetItemTooltip("%s", output.hint);
                }
                return false;
            }
        }

        bool GroupItem(CameraView& view, const DebugGroup& group)
        {
            if (group.entries[0] == Display::Rendered)
                return GroupMenu(view, group);
            if (!ImGui::BeginMenu(group.name))
                return false;
            bool changed = GroupMenu(view, group);
            ImGui::EndMenu();
            return changed;
        }

        void Sphere(ImDrawList* dl, ImVec2 c, float r, Glyph glyph)
        {
            ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
            ImU32 shade = ImGui::GetColorU32(ImGuiCol_TextDisabled, .75f);
            auto point = [&](float x, float y) { return ImVec2(c.x + r * x, c.y + r * y); };
            auto line = [&](float x, float y, float u, float v)
            { dl->AddLine(point(x, y), point(u, v), ink, r * .14f); };
            dl->AddCircleFilled(c, r, shade, 24);
            switch (glyph)
            {
            case Glyph::Sun:
                dl->AddCircleFilled(c, r * .36f, ink, 12);
                for (int i = 0; i < 8; ++i)
                {
                    float x = std::cos(i * .785398f), y = std::sin(i * .785398f);
                    line(x * .53f, y * .53f, x * .86f, y * .86f);
                }
                break;
            case Glyph::Half:
                dl->PathArcTo(c, r, .78f, 3.92f, 16);
                dl->PathFillConvex(ink);
                break;
            case Glyph::Gloss:
                dl->AddEllipseFilled(point(-.25f, -.38f), {r * .44f, r * .22f}, ink, -.56f, 12);
                dl->AddCircleFilled(point(.48f, .48f), r * .14f, ink);
                break;
            case Glyph::Grid:
            case Glyph::Cells:
                dl->AddEllipse(c, {r * .45f, r}, ink, 0, 20, r * .14f);
                line(-.94f, 0, .94f, 0);
                if (glyph == Glyph::Cells)
                    line(-.75f, -.53f, .75f, -.53f);
                break;
            case Glyph::Rings:
                dl->AddCircle(c, r * .5f, ink, 18, r * .14f);
                break;
            case Glyph::Dots:
                for (int i = -1; i <= 1; ++i)
                    for (int j = -1; j <= 1; ++j)
                        dl->AddCircleFilled(point(.51f * i, .51f * j), r * .12f, ink, 8);
                break;
            case Glyph::Triangle:
                dl->AddTriangleFilled(point(0, -.82f), point(.74f, .45f), point(-.74f, .45f), ink);
                dl->AddCircleFilled(point(0, 0), r * .18f, shade);
                break;
            case Glyph::Facets:
                line(-.82f, .44f, 0, -.87f);
                line(0, -.87f, .82f, .44f);
                line(.82f, .44f, -.82f, .44f);
                break;
            case Glyph::Stripes:
            case Glyph::Layers:
                for (int i = -1; i <= 1; ++i)
                {
                    float a = .38f * i, b = std::sqrt(.83f - a * a);
                    if (glyph == Glyph::Layers)
                        line(-b, a, b, a);
                    else
                        line((a - b) * .707f, (a + b) * .707f, (a + b) * .707f, (a - b) * .707f);
                }
                break;
            }
            dl->AddCircle(c, r, ink, 24, r * .13f);
        }
    } // namespace

    bool VisibilityMenu(CameraView& v)
    {
        static_assert(std::size(visibilityViews) == kMaterialWritesView + 1);
        bool changed = false;
        for (uint32_t i = 0; i < std::size(visibilityViews); ++i)
        {
            const bool selected = v.display == Display::VisibilityBuffer && v.ubo.visibilityDebug == i;
            if (ImGui::MenuItem(visibilityViews[i].name, nullptr, selected) && !selected)
            {
                v.SetDisplay(Display::VisibilityBuffer);
                v.rebuild |= (v.ubo.visibilityDebug >= kMaterialProgramView) != (i >= kMaterialProgramView);
                v.ubo.visibilityDebug = i;
                v.reset = true;
                changed = true;
            }
            ImGui::SetItemTooltip("%s", visibilityViews[i].hint);
        }
        return changed;
    }

    bool DirectMenu(CameraView& v)
    {
        bool changed = false;
        for (uint32_t i = 0; i < std::size(directViews); ++i)
        {
            if (i == 4 || i == 7) ImGui::Separator();
            bool selected = v.display == Display::DirectDenoiser && v.directChannel == i;
            if (ImGui::MenuItem(directViews[i].name, nullptr, selected) && !selected)
            {
                v.SetDisplay(Display::DirectDenoiser);
                v.directChannel = i;
                changed = true;
            }
            ImGui::SetItemTooltip("%s", directViews[i].hint);
        }
        return changed;
    }

    bool DebugQueueFilter(CameraView& v, bool toolbar)
    {
        constexpr const char* names[]{"Opaque", "Transparency", "Transmission"};
        static_assert(std::size(names) == uint32_t(RasterQueue::Count));
        auto mask = v.DebugQueues();
        const char* preview = mask == kAllRasterQueues ? "All queues" : "Multiple queues";
        for (uint32_t i = 0; i < std::size(names); ++i)
            if (mask == RasterQueueBit(RasterQueue(i))) preview = names[i];
        if (toolbar)
        {
            float side = ImGui::GetFrameHeight();
            if (UI::ToolbarTab(PSI_FILTER "##queueFilter", mask != kAllRasterQueues, {side, side}))
                ImGui::OpenPopup("Debug queues");
            ImGui::SetItemTooltip("Debug views: %s\nDoes not filter the rendered view.", preview);
        }
        if (toolbar ? ImGui::BeginPopup("Debug queues") : ImGui::BeginCombo("##debugQueues", preview))
        {
            if (ImGui::Selectable("All queues", mask == kAllRasterQueues))
                mask = kAllRasterQueues;
            ImGui::Separator();
            bool combine = ImGui::GetIO().KeyCtrl;
            for (uint32_t i = 0; i < std::size(names); ++i)
            {
                uint32_t bit = RasterQueueBit(RasterQueue(i));
                if (ImGui::Selectable(names[i], mask != kAllRasterQueues && (mask & bit),
                                      combine ? ImGuiSelectableFlags_NoAutoClosePopups : 0))
                {
                    mask = combine && mask != kAllRasterQueues ? mask ^ bit : bit;
                    if (!mask) mask = kAllRasterQueues;
                }
            }
            ImGui::TextDisabled("Ctrl-click to combine queues");
            if (toolbar) ImGui::EndPopup();
            else ImGui::EndCombo();
        }
        if (mask == v.DebugQueues()) return false;
        v.DebugQueues() = mask;
        v.rebuild |= v.display != Display::Rendered || v.config.probeDebug != 0;
        return true;
    }

    bool DisplayChoices(CameraView& view)
    {
        for (const auto& group : groups)
            if (group.Available(view) && GroupItem(view, group))
                return true;
        return false;
    }

    bool ShadingRow(CameraView& v, bool engines, RHIDeviceCapabilities const& caps, float reserveWidth)
    {
        constexpr Pipeline engineOrder[] = {Pipeline::Progressive, Pipeline::Realtime, Pipeline::Raster};
        constexpr Glyph engineGlyphs[] = {Glyph::Gloss, Glyph::Stripes, Glyph::Grid};
        float side = ImGui::GetFrameHeight();
        float available = ImGui::GetContentRegionAvail().x - reserveWidth;
        int slots = std::max(1, int((available + UI::Pixels(1)) / (side + UI::Pixels(1))));
        int visible = 0;
        bool changed = false;
        ImGui::PushID(engines ? "Engines" : "Debug views");
        int total = engines ? int(std::size(engineOrder)) : int(std::ranges::count_if(groups,
            [&](const DebugGroup& group) { return group.Available(v); }));
        bool overflow = total > slots;
        bool menu = false;
        for (int i = 0; i < (engines ? int(std::size(engineOrder)) : int(std::size(groups))); ++i)
        {
            const auto* group = engines ? nullptr : &groups[i];
            if (group && !group->Available(v))
                continue;
            if (overflow && !menu && visible == slots - 1)
            {
                if (visible)
                    ImGui::SameLine(0, UI::Pixels(1));
                if (ImGui::ArrowButton("More", ImGuiDir_Down))
                    ImGui::OpenPopup("Choices");
                ImGui::SetItemTooltip("%s", engines ? "More renderers" : "More debug views");
                menu = ImGui::BeginPopup("Choices");
                if (!menu)
                    break;
            }
            Pipeline engine = engines ? engineOrder[i] : v.pipeline;
            const char* label = engines ? pipelineNames[int(engine)] : group->name;
            bool active = engines ? v.pipeline == engine : group->Active(v);
            bool submenu = group && group->entries[0] != Display::Rendered;
            if (menu && group)
            {
                changed |= GroupItem(v, *group);
                continue;
            }
            bool enabled = !engines || (engine == Pipeline::Raster ? caps.meshShaders : caps.raytracingInline);
            ImGui::BeginDisabled(!enabled);
            bool clicked;
            if (menu)
                clicked = ImGui::MenuItem(label, nullptr, active);
            else
            {
                if (visible)
                    ImGui::SameLine(0, UI::Pixels(1));
                ImGui::PushStyleColor(ImGuiCol_Button,
                                      ImGui::GetStyleColorVec4(active ? ImGuiCol_HeaderActive : ImGuiCol_FrameBg));
                ImGui::PushID(label);
                clicked = ImGui::Button("##sphere", {side, side});
                ImGui::PopID();
                ImGui::PopStyleColor();
                ImVec2 min = ImGui::GetItemRectMin();
                auto* draw = ImGui::GetWindowDrawList();
                Sphere(draw, {min.x + side * .5f, min.y + side * .48f}, side * .30f,
                       engines ? engineGlyphs[i] : group->glyph);
                if (submenu)
                {
                    auto corner = min + ImVec2(side * .92f, side * .90f);
                    float d = side * .18f;
                    draw->AddTriangleFilled(corner, {corner.x - d, corner.y}, {corner.x, corner.y - d},
                                            ImGui::GetColorU32(ImGuiCol_Text));
                }
                if (active)
                    draw->AddLine({min.x + 1, min.y + side - 1}, {min.x + side - 1, min.y + side - 1},
                                  ImGui::GetColorU32(ImGuiCol_TabSelectedOverline), UI::Pixels(2));
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                {
                    const char* requirement = engine == Pipeline::Raster ? " (requires mesh shaders)" : " (requires ray queries)";
                    if (submenu && active && group->count > 1)
                        ImGui::SetTooltip("%s / %s", label, outputs[int(v.display)].name);
                    else
                        ImGui::SetTooltip("%s%s", label, enabled ? "" : requirement);
                }
            }
            ImGui::EndDisabled();
            if (submenu)
            {
                if (clicked) ImGui::OpenPopup(label);
                if (ImGui::IsPopupOpen(label))
                    ImGui::SetNextWindowPos({ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y}, ImGuiCond_Appearing);
                if (ImGui::BeginPopup(label))
                {
                    changed |= GroupMenu(v, *group);
                    ImGui::EndPopup();
                }
            }
            else if (clicked && !active)
            {
                if (engines)
                    v.SetPipeline(engine);
                else
                    v.SetDisplay(Display::Rendered);
                changed = true;
            }
            ++visible;
        }
        if (menu)
            ImGui::EndPopup();
        ImGui::PopID();
        return changed;
    }
} // namespace Editor
