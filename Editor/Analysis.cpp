#include <Fonts/PlexSansIcon.h>
#include <imgui_internal.h>
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    void CameraView::GraphCanvas::Layout(Span<const Renderer::DebugGraphNode> nodes,
                                         Span<const Renderer::DebugGraphEdge> edges)
    {
        size_t maxDepth = 0;
        for (auto const& n : nodes)
            if (n.used)
            {
                ++activeCount;
                maxDepth = std::max(maxDepth, n.depth);
            }
        if (!activeCount)
            return;
        Vector<size_t> counts(maxDepth + 1, 0, GLOBAL_ALLOC), rows(maxDepth + 1, 0, GLOBAL_ALLOC);
        for (auto const& n : nodes)
            if (n.used)
                ++counts[n.depth];
        auto maxRows = *Ranges::max_element(counts);
        constexpr float spacingX = 260, spacingY = 72;
        positions.resize(nodes.size());
        for (auto const& n : nodes)
            if (n.used)
            {
                float row = .5f * float(maxRows - counts[n.depth]) + float(rows[n.depth]++);
                positions[n.handle] = {float(maxDepth - n.depth) * spacingX, row * spacingY};
            }
        width = maxDepth * spacingX + nodeWidth;
        height = (maxRows - 1) * spacingY + nodeHeight;
        edgeCount = std::count_if(edges.begin(), edges.end(),
                                  [&](auto const& e) { return nodes[e.consumer].used && nodes[e.producer].used; });
    }

    namespace
    {
        void DrawGraphCanvas(CameraView& v, int& selectedPass)
        {
            if (!v.graph)
                return;
            auto& state = v.graphCanvas;
            auto const& nodes = v.passes;
            auto const& edges = v.edges;
            constexpr float nodeWidth = CameraView::GraphCanvas::nodeWidth,
                            nodeHeight = CameraView::GraphCanvas::nodeHeight;
            auto const& positions = state.positions;

            ImGui::SetNextItemWidth(160.0f);
            ImGui::SliderFloat("Zoom", &state.zoom, .01f, 3.0f, "%.2fx");
            ImGui::SameLine();
            if (ImGui::Button(PSI_REFRESH " Fit"))
                state.fitPending = true;
            ImGui::SameLine();
            if (ImGui::Button("Copy GraphViz"))
                ImGui::SetClipboardText(v.graph->DbgDumpGraphviz().c_str());
            ImGui::SameLine();
            ImGui::TextDisabled("%zu passes, %zu dependencies | Wheel: zoom, drag: pan", state.activeCount,
                                state.edgeCount);

            if (!state.activeCount)
            {
                ImGui::TextUnformatted("No active passes.");
                return;
            }

            ImVec2 graphCenter{state.width * .5f, state.height * .5f};

            ImVec2 canvasSize = ImGui::GetContentRegionAvail();
            canvasSize.x = std::max(canvasSize.x, 1.0f);
            canvasSize.y = std::max(canvasSize.y, 1.0f);
            ImGui::BeginChild("RenderGraphCanvas", canvasSize, true,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            ImVec2 canvasPos = ImGui::GetCursorScreenPos();
            ImVec2 innerSize = ImGui::GetContentRegionAvail();
            innerSize.x = std::max(innerSize.x, 1.0f);
            innerSize.y = std::max(innerSize.y, 1.0f);
            ImGui::InvisibleButton("RenderGraphDragSurface", innerSize,
                                   ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);

            bool hovered = ImGui::IsItemHovered();
            ImGuiIO& io = ImGui::GetIO();
            ImVec2 canvasCenter{canvasPos.x + innerSize.x * 0.5f, canvasPos.y + innerSize.y * 0.5f};
            if (state.fitPending)
            {
                float fitX = std::max(innerSize.x - 60.0f, 1.0f) / state.width;
                float fitY = std::max(innerSize.y - 60.0f, 1.0f) / state.height;
                state.zoom = std::clamp(std::min(fitX, fitY), .01f, 1.5f);
                state.pan = {};
                state.fitPending = false;
            }
            if (hovered && io.MouseWheel != 0.0f)
            {
                float oldZoom = state.zoom;
                float newZoom = std::clamp(oldZoom * (io.MouseWheel > 0.0f ? 1.1f : 1.0f / 1.1f), .01f, 3.0f);
                float zoomRatio = newZoom / oldZoom;
                ImVec2 mouseFromCenter{io.MousePos.x - canvasCenter.x - state.pan.x,
                                       io.MousePos.y - canvasCenter.y - state.pan.y};
                state.pan.x += mouseFromCenter.x * (1.0f - zoomRatio);
                state.pan.y += mouseFromCenter.y * (1.0f - zoomRatio);
                state.zoom = newZoom;
            }
            if (ImGui::IsItemActive() &&
                (ImGui::IsMouseDragging(ImGuiMouseButton_Left) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle)))
            {
                state.pan.x += io.MouseDelta.x;
                state.pan.y += io.MouseDelta.y;
            }

            auto transform = [&](ImVec2 point)
            {
                return ImVec2{
                    canvasCenter.x + state.pan.x + (point.x - graphCenter.x) * state.zoom,
                    canvasCenter.y + state.pan.y + (point.y - graphCenter.y) * state.zoom,
                };
            };

            ImDrawList* drawList = ImGui::GetWindowDrawList();
            ImVec2 canvasMax{canvasPos.x + innerSize.x, canvasPos.y + innerSize.y};
            drawList->AddRectFilled(canvasPos, canvasMax, IM_COL32(18, 18, 18, 255));
            drawList->PushClipRect(canvasPos, canvasMax, true);

            float gridSpacing = 32.0f * state.zoom;
            if (gridSpacing >= 8.0f)
            {
                float offsetX = std::fmod(canvasCenter.x + state.pan.x, gridSpacing);
                float offsetY = std::fmod(canvasCenter.y + state.pan.y, gridSpacing);
                for (float x = canvasPos.x + offsetX; x < canvasMax.x; x += gridSpacing)
                    drawList->AddLine({x, canvasPos.y}, {x, canvasMax.y}, IM_COL32(255, 255, 255, 12));
                for (float y = canvasPos.y + offsetY; y < canvasMax.y; y += gridSpacing)
                    drawList->AddLine({canvasPos.x, y}, {canvasMax.x, y}, IM_COL32(255, 255, 255, 12));
            }

            for (auto const& edge : edges)
            {
                if (!nodes[edge.consumer].used || !nodes[edge.producer].used)
                    continue;
                ImVec2 consumer = positions[edge.consumer];
                ImVec2 producer = positions[edge.producer];
                ImVec2 start = transform({producer.x + nodeWidth, producer.y + nodeHeight * 0.5f});
                ImVec2 end = transform({consumer.x, consumer.y + nodeHeight * 0.5f});
                float middleX = (start.x + end.x) * 0.5f;
                ImU32 edgeColor = IM_COL32(180, 190, 205, 150);
                drawList->AddLine(start, {middleX, start.y}, edgeColor, 1.5f);
                drawList->AddLine({middleX, start.y}, {middleX, end.y}, edgeColor, 1.5f);
                drawList->AddLine({middleX, end.y}, end, edgeColor, 1.5f);
                float arrowSize = std::clamp(6.0f * state.zoom, 3.0f, 7.0f);
                drawList->AddTriangleFilled(end, {end.x - arrowSize, end.y - arrowSize * 0.65f},
                                            {end.x - arrowSize, end.y + arrowSize * 0.65f}, edgeColor);
            }

            for (auto const& node : nodes)
            {
                if (!node.used)
                    continue;
                ImVec2 nodeMin = transform(positions[node.handle]);
                ImVec2 nodeMax{nodeMin.x + nodeWidth * state.zoom, nodeMin.y + nodeHeight * state.zoom};
                bool nodeHovered = hovered && io.MousePos.x >= nodeMin.x && io.MousePos.x <= nodeMax.x &&
                    io.MousePos.y >= nodeMin.y && io.MousePos.y <= nodeMax.y;
                ImU32 fill = node.epilogue                       ? IM_COL32(45, 150, 70, 255)
                    : node.queue == RHIDeviceQueueType::Graphics ? IM_COL32(180, 105, 45, 255)
                                                                 : IM_COL32(45, 135, 95, 255);
                drawList->AddRectFilled(nodeMin, nodeMax, fill, 5.0f);
                drawList->AddRect(nodeMin, nodeMax,
                                  (nodeHovered || selectedPass == int(node.handle)) ? IM_COL32(255, 220, 100, 255)
                                                                                    : IM_COL32(0, 0, 0, 180),
                                  5.0f, 0, nodeHovered ? 2.0f : 1.0f);

                if (state.zoom >= 0.55f)
                {
                    drawList->PushClipRect({nodeMin.x + 6.0f, nodeMin.y + 3.0f}, {nodeMax.x - 4.0f, nodeMax.y - 3.0f},
                                           true);
                    drawList->AddText({nodeMin.x + 7.0f, nodeMin.y + 4.0f}, IM_COL32(255, 255, 255, 255),
                                      node.name.data(), node.name.data() + node.name.size());
                    char details[96];
                    std::snprintf(details, sizeof(details), "#%zu  depth %zu  group %d",
                                  static_cast<size_t>(node.handle), node.depth, node.groupIndex);
                    drawList->AddText({nodeMin.x + 7.0f, nodeMin.y + 23.0f}, IM_COL32(235, 235, 235, 190), details);
                    drawList->PopClipRect();
                }

                if (nodeHovered && ImGui::IsMouseReleased(0) && !ImGui::IsMouseDragPastThreshold(0))
                    selectedPass = int(node.handle);
                if (nodeHovered)
                {
                    ImGui::BeginTooltip();
                    ImGui::TextUnformatted(node.name.data(), node.name.data() + node.name.size());
                    ImGui::Text("Pass #%zu | Depth %zu | Order %zu | Group %d", static_cast<size_t>(node.handle),
                                node.depth, node.ord, node.groupIndex);
                    ImGui::TextUnformatted(node.queue == RHIDeviceQueueType::Graphics ? "Graphics queue"
                                                                                      : "Compute queue");
                    for (auto const& edge : edges)
                        if (edge.consumer == node.handle)
                            ImGui::BulletText("%s  /  %s", nodes[edge.producer].name.data(), edge.resourceName.data());
                    ImGui::EndTooltip();
                }
            }

            drawList->PopClipRect();
            ImGui::EndChild();
        }

        void PassCard(CameraView const& v, PassHandle handle, float width, int& selectedPass)
        {
            auto const& pass = v.passes[handle];
            const auto p = ImGui::GetCursorScreenPos();
            const float h = UI::Pixels(58);
            ImGui::PushID(int(handle));
            bool clicked = ImGui::InvisibleButton("Pass", {width, h});
            auto* draw = ImGui::GetWindowDrawList();
            ImGuiCol bg = ImGui::IsItemHovered() ? ImGuiCol_HeaderHovered
                : selectedPass == int(handle)    ? ImGuiCol_Header
                                                 : ImGuiCol_TableHeaderBg;
            draw->AddRectFilled(p, {p.x + width, p.y + h}, ImGui::GetColorU32(bg));
            draw->AddRectFilled(p, {p.x + UI::Pixels(2), p.y + h}, ImGui::GetColorU32(ImGuiCol_TextLink));
            draw->PushClipRect(p, {p.x + width, p.y + h}, true);
            draw->AddText({p.x + UI::Pixels(10), p.y + UI::Pixels(9)}, ImGui::GetColorU32(ImGuiCol_Text),
                          pass.name.data(), pass.name.data() + pass.name.size());
            const char* queue = pass.queue == RHIDeviceQueueType::Compute ? "Compute" : "Graphics";
            auto info = handle < v.profile.size() && v.profile[handle].Split()
                ? Format("{}     {:.3f} ms", queue, v.profile[handle].CommandsMS()) : String(queue);
            draw->AddText({p.x + UI::Pixels(10), p.y + UI::Pixels(34)}, ImGui::GetColorU32(ImGuiCol_PlotLines),
                          info.c_str());
            draw->PopClipRect();
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%.*s", int(pass.name.size()), pass.name.data());
            if (clicked)
                selectedPass = int(handle);
            ImGui::PopID();
        }
    } // namespace
    void Workspace::DrawGraph()
    {
        if (!UI::BeginPanel("Render graph###Analysis"))
        {
            ImGui::End();
            return;
        }
        auto& v = View(ActiveView());
        if (ImGui::BeginMenuBar())
        {
            if (UI::ToolbarTab(PSI_SITEMAP "  Render graph", graphTab == 0))
                graphTab = 0;
            if (UI::ToolbarTab("Profiler", graphTab == 1))
                graphTab = 1;
            if (UI::ToolbarTab("Memory", graphTab == 2))
                graphTab = 2;
            if (UI::ToolbarTab("Console", graphTab == 3))
                graphTab = 3;
            ImGui::Separator();
            ImGui::TextDisabled("%s  /  %s", v.name.c_str(),
                                v.pipeline == Pipeline::Raster            ? "Rasterizer"
                                    : v.pipeline == Pipeline::Progressive ? "Progressive PT"
                                                                          : "Realtime PT");
            ImGui::EndMenuBar();
        }
        if (graphTab == 0)
        {
            if (UI::ToolbarTab("Graph", !graphResources))
                graphResources = false;
            ImGui::SameLine();
            if (UI::ToolbarTab("Resources", graphResources))
                graphResources = true;
            if (!graphResources)
                DrawGraphCanvas(v, selectedPass);
        }
        if (graphTab == 0 && graphResources && v.graph && !v.passes.empty())
        {
            // Inspect logical descriptions only. An intermediate image may already have been reused.
            auto all = v.graph->GetTrackedResources() | std::views::filter([](auto const& resource)
            {
                return resource.lifetime.Used() && (resource.desc.template GetIf<RHITextureDesc>() ||
                                                     resource.desc.template GetIf<RHITexture*>());
            });
            if (all.empty())
            {
                ImGui::TextDisabled("No active textures.");
                ImGui::End();
                return;
            }
            auto selectedTexture =
                std::find_if(all.begin(), all.end(), [&](auto const& t) { return t.name == v.inspectedResource; });
            if (selectedTexture == all.end())
            {
                selectedTexture =
                    std::find_if(all.begin(), all.end(), [](auto const& t) { return t.name == "GBuffer 1 [0]"; });
                if (selectedTexture == all.end())
                    selectedTexture = all.begin();
                v.inspectedResource = selectedTexture->name;
            }
            const float sidebar = std::min(ImGui::GetContentRegionAvail().x * .28f,
                                           std::max(UI::Pixels(140), ImGui::GetContentRegionAvail().x * .18f));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_WindowBg));
            if (ImGui::BeginChild("Resource list", {sidebar, 0}))
            {
                ImGui::TextUnformatted("Resources");
                ImGui::Separator();
                for (auto it = all.begin(); it != all.end(); ++it)
                {
                    ImGui::PushID(int(it->handle));
                    if (ImGui::Selectable(it->name.c_str(), it == selectedTexture))
                    {
                        v.inspectedResource = it->name;
                        selectedTexture = it;
                        selectedPass = -1;
                    }
                    ImGui::PopID();
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleColor();
            ImGui::SameLine();
            if (ImGui::BeginChild("Dependencies", {0, 0}, ImGuiChildFlags_AlwaysUseWindowPadding))
            {
                ImGui::TextUnformatted("Pass dependencies");
                ImGui::SameLine();
                ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_CheckMark), "%s", selectedTexture->name.c_str());
                ImGui::Separator();
                auto* desc = selectedTexture->desc.GetIf<RHITextureDesc>();
                auto const& d = desc ? *desc : selectedTexture->desc.Get<RHITexture*>()->mDesc;
                ImGui::TextDisabled("%s    %u x %u    %u mip(s)    %u layer(s)", format_as(d.format),
                                    d.extent.x, d.extent.y, d.mipLevels, d.arrayLayers);
                if (selectedTexture->aliasesMemory)
                    ImGui::TextDisabled("Shares allocation with other transient resources");
                ImGui::Spacing();
                float w = ImGui::GetContentRegionAvail().x;
                float card = std::max(1.f, std::min(w * .40f, UI::Pixels(240)));
                float gap = std::max(1.f, std::min(w - 2 * card, UI::Pixels(128)));
                int row = 0;
                for (auto const& e : v.edges)
                {
                    if (e.resourceName != selectedTexture->name || e.producer >= v.passes.size() ||
                        e.consumer >= v.passes.size())
                        continue;
                    if (!v.passes[e.producer].used || !v.passes[e.consumer].used)
                        continue;
                    ImGui::PushID(row++);
                    PassCard(v, e.producer, card, selectedPass);
                    auto origin = ImGui::GetItemRectMin();
                    ImVec2 a{origin.x + card, origin.y + UI::Pixels(29)}, b{a.x + gap, a.y};
                    auto* draw = ImGui::GetWindowDrawList();
                    auto line = ImGui::GetColorU32(ImGuiCol_TextLink);
                    draw->AddLine(a, b, line);
                    draw->AddLine(b, {b.x - UI::Pixels(7), b.y - UI::Pixels(4)}, line);
                    draw->AddLine(b, {b.x - UI::Pixels(7), b.y + UI::Pixels(4)}, line);
                    ImGui::SameLine(0, gap);
                    PassCard(v, e.consumer, card, selectedPass);
                    ImGui::PopID();
                }
                if (!row)
                    ImGui::TextDisabled("No recorded pass dependencies for this texture.");
                if (selectedPass >= 0 && size_t(selectedPass) < v.passes.size())
                {
                    ImGui::Separator();
                    ImGui::TextUnformatted(v.passes[selectedPass].name.data());
                    for (auto const& e : v.edges)
                        if (e.consumer == PassHandle(selectedPass) && e.producer < v.passes.size())
                            ImGui::BulletText("%s   /   %s", v.passes[e.producer].name.data(), e.resourceName.data());
                }
            }
            ImGui::EndChild();
        }
        if (graphTab == 1)
            v.DrawProfiler(*this);
        if (graphTab == 2)
            DrawMemory(v);
        if (graphTab == 3)
            DrawConsole();
        ImGui::End();
    }
} // namespace Editor
