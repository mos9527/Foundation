#include "Style.hpp"
#include "View.hpp"
#include <Fonts/PlexSansIcon.h>
#include <Renderer/Shaders/MaterialBins.h>

namespace Editor
{
    namespace
    {
        enum class Glyph
        {
            Gloss,
            Stripes,
            Grid,
            Solid,
            Half,
            Target,
            Rings,
            Diffuse,
            Specular,
            Dots,
            Facets,
            Layers,
            Tiles,
            Cap,
            Cells,
            Occupancy,
            Energy,
            Sun,
            Shadow,
            Vector,
            Triangle
        };
        constexpr Glyph outputGlyphs[] = {Glyph::Gloss,  Glyph::Half,      Glyph::Solid,    Glyph::Target,
                                          Glyph::Rings,  Glyph::Diffuse,   Glyph::Specular, Glyph::Dots,
                                          Glyph::Sun,    Glyph::Target,
                                          Glyph::Facets, Glyph::Layers,    Glyph::Tiles,    Glyph::Cap,
                                          Glyph::Cells,  Glyph::Occupancy, Glyph::Energy,
                                          Glyph::Sun,    Glyph::Shadow,    Glyph::Vector, Glyph::Triangle, Glyph::Rings};
        static_assert(std::size(outputGlyphs) == std::size(outputs));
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
            case Glyph::Vector:
                line(-.62f, .62f, .54f, -.54f);
                line(.54f, -.54f, -.16f, -.54f);
                line(.54f, -.54f, .54f, .16f);
                break;
            case Glyph::Sun:
                dl->AddCircleFilled(c, r * .36f, ink, 12);
                for (int i = 0; i < 8; ++i)
                {
                    float x = std::cos(i * .785398f), y = std::sin(i * .785398f);
                    line(x * .53f, y * .53f, x * .86f, y * .86f);
                }
                break;
            case Glyph::Shadow:
                dl->AddCircleFilled(point(-.23f, -.27f), r * .36f, ink, 12);
                dl->AddEllipseFilled(point(.18f, .47f), {r * .55f, r * .16f}, ink);
                break;
            case Glyph::Solid:
                dl->AddCircleFilled(c, r, ink, 24);
                break;
            case Glyph::Half:
            case Glyph::Diffuse:
                dl->PathArcTo(c, r, glyph == Glyph::Half ? .78f : 2.35f, glyph == Glyph::Half ? 3.92f : 5.49f, 16);
                dl->PathFillConvex(ink);
                break;
            case Glyph::Gloss:
            case Glyph::Specular:
            case Glyph::Cap:
                dl->AddEllipseFilled(point(-.25f, -.38f), {r * .44f, r * .22f}, ink, -.56f, 12);
                if (glyph == Glyph::Gloss)
                    dl->AddCircleFilled(point(.48f, .48f), r * .14f, ink);
                if (glyph == Glyph::Cap)
                    line(-.76f, .46f, .76f, .46f);
                break;
            case Glyph::Grid:
            case Glyph::Cells:
            case Glyph::Tiles:
                dl->AddEllipse(c, {r * .45f, r}, ink, 0, 20, r * .14f);
                line(-.94f, 0, .94f, 0);
                if (glyph != Glyph::Grid)
                    line(-.75f, -.53f, .75f, -.53f);
                if (glyph == Glyph::Tiles)
                    line(-.75f, .53f, .75f, .53f);
                break;
            case Glyph::Rings:
            case Glyph::Target:
                dl->AddCircle(c, r * .5f, ink, 18, r * .14f);
                if (glyph == Glyph::Target)
                {
                    line(-.9f, 0, .9f, 0);
                    line(0, -.9f, 0, .9f);
                }
                break;
            case Glyph::Dots:
            case Glyph::Occupancy:
                for (int i = -1; i <= 1; ++i)
                    for (int j = -1; j <= 1; ++j)
                        dl->AddCircleFilled(point(.51f * i, .51f * j), r * (glyph == Glyph::Dots ? .1f : .19f), ink, 8);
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
            case Glyph::Energy:
                for (int i = -1; i <= 1; ++i)
                {
                    float a = .38f * i, b = std::sqrt(.83f - a * a);
                    if (glyph == Glyph::Layers)
                        line(-b, a, b, a);
                    else
                        line((a - b) * .707f, (a + b) * .707f, (a + b) * .707f, (a - b) * .707f);
                }
                if (glyph == Glyph::Energy)
                    dl->AddCircleFilled(c, r * .34f, ink);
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
        if (v.config.EffectiveRasterLocalLightPeriod() > 1)
        {
            if (ImGui::MenuItem("Directional history", nullptr, (v.directChannel & 256u) != 0))
            {
                v.directChannel ^= 256u;
                v.SetDisplay(Display::DirectDenoiser);
                auto index = v.directChannel & 255u;
                if (index < 4 || index == 6) v.directChannel = (v.directChannel & 256u) | 4u;
                changed = true;
            }
            ImGui::SetItemTooltip("Inspect the directional stream in temporal and confidence views. Off selects local lights.");
            ImGui::Separator();
        }
        for (uint32_t i = 0; i < std::size(directViews); ++i)
        {
            if (i == 4 || i == 7) ImGui::Separator();
            bool selected = v.display == Display::DirectDenoiser && (v.directChannel & 255u) == i;
            if (ImGui::MenuItem(directViews[i].name, nullptr, selected) && !selected)
            {
                v.SetDisplay(Display::DirectDenoiser);
                v.directChannel = (v.directChannel & 256u) | i;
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
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {UI::Pixels(1), ImGui::GetStyle().ItemSpacing.y});
        int total = engines ? 3 : 0;
        auto showOutput = [&](Display output) { return output != Display::TextureLOD && v.Supports(output); };
        if (!engines)
            for (int i = 0; i < int(Display::Count); ++i)
                total += showOutput(Display(i));
        bool overflow = total > slots;
        bool menu = false;
        for (int i = 0; i < (engines ? 3 : int(Display::Count)); ++i)
        {
            if (!engines && !showOutput(Display(i)))
                continue;
            if (overflow && visible == slots - 1)
            {
                if (visible)
                    ImGui::SameLine();
                if (ImGui::ArrowButton("More", ImGuiDir_Down))
                    ImGui::OpenPopup("Choices");
                ImGui::SetItemTooltip("%s", engines ? "More renderers" : "More debug views");
                menu = ImGui::BeginPopup("Choices");
                if (!menu)
                    break;
            }
            Pipeline engine = engines ? engineOrder[i] : v.pipeline;
            const char* label = engines ? pipelineNames[int(engine)] : outputs[i].name;
            bool active = engines ? v.pipeline == engine : v.display == Display(i);
            const bool visibility = !engines && Display(i) == Display::VisibilityBuffer;
            const bool denoiser = !engines && Display(i) == Display::DirectDenoiser;
            if (menu && (visibility || denoiser))
            {
                if (ImGui::BeginMenu(label))
                {
                    changed |= visibility ? VisibilityMenu(v) : DirectMenu(v);
                    ImGui::EndMenu();
                }
                ++visible;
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
                    ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_Button,
                                      ImGui::GetStyleColorVec4(active ? ImGuiCol_HeaderActive : ImGuiCol_FrameBg));
                ImGui::PushID(label);
                clicked = ImGui::Button("##sphere", {side, side});
                ImGui::PopID();
                ImGui::PopStyleColor();
                ImVec2 min = ImGui::GetItemRectMin();
                auto* draw = ImGui::GetWindowDrawList();
                Sphere(draw, {min.x + side * .5f, min.y + side * .48f}, side * .30f,
                       engines ? engineGlyphs[i] : outputGlyphs[i]);
                if (active)
                    draw->AddLine({min.x + 1, min.y + side - 1}, {min.x + side - 1, min.y + side - 1},
                                  ImGui::GetColorU32(ImGuiCol_TabSelectedOverline), UI::Pixels(2));
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                {
                    const char* requirement = engine == Pipeline::Raster ? " (requires mesh shaders)" : " (requires ray queries)";
                    if (!engines && outputs[i].hint)
                        ImGui::SetTooltip("%s\n%s", label, outputs[i].hint);
                    else
                        ImGui::SetTooltip("%s%s", label, enabled ? "" : requirement);
                }
            }
            ImGui::EndDisabled();
            if (visibility || denoiser)
            {
                if (clicked) ImGui::OpenPopup(label);
                if (ImGui::BeginPopup(label))
                {
                    changed |= visibility ? VisibilityMenu(v) : DirectMenu(v);
                    ImGui::EndPopup();
                }
            }
            else if (clicked && !active)
            {
                if (engines)
                    v.SetPipeline(engine);
                else
                    v.SetDisplay(Display(i));
                changed = true;
            }
            ++visible;
        }
        if (menu)
            ImGui::EndPopup();
        ImGui::PopStyleVar();
        ImGui::PopID();
        return changed;
    }
} // namespace Editor
