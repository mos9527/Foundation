#include <Fonts/PlexSansIcon.h>
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    namespace
    {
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
            auto info = handle < v.times.size() ? Format("{}     {:.3f} ms", queue, v.times[handle]) : String(queue);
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
        auto& v = views[focused];
        if (ImGui::BeginMenuBar())
        {
            if (UI::ToolbarTab(PSI_SITEMAP "  Render graph", graphTab == 0))
                graphTab = 0;
            if (UI::ToolbarTab("Profiler", graphTab == 1))
                graphTab = 1;
            if (UI::ToolbarTab("Memory", graphTab == 2))
                graphTab = 2;
            ImGui::Separator();
            ImGui::TextDisabled("%s  /  %s", focused ? "Camera B" : "Camera A",
                                v.pipeline == Pipeline::Raster            ? "Rasterizer"
                                    : v.pipeline == Pipeline::Progressive ? "Progressive PT"
                                                                          : "Realtime PT");
            ImGui::EndMenuBar();
        }
        if (graphTab == 0 && !v.textures.empty())
        {
            auto& all = v.textures;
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
                    ImGui::PushID(int(it->resourceHandle));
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
                auto const& d = selectedTexture->view->GetTexture()->mDesc;
                ImGui::TextDisabled("%s    %u x %u    %u mip(s)    %u layer(s)", format_as(selectedTexture->format),
                                    d.extent.x, d.extent.y, d.mipLevels, d.arrayLayers);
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
        if (graphTab == 1 && ImGui::BeginTable("Pass timings", 2, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg))
        {
            ImGui::TableSetupColumn("Pass");
            ImGui::TableSetupColumn("GPU time");
            ImGui::TableHeadersRow();
            for (auto const& p : v.passes)
                if (p.used)
                {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextUnformatted(p.name.data());
                    ImGui::TableSetColumnIndex(1);
                    if (p.handle < v.times.size())
                        ImGui::Text("%.3f ms", v.times[p.handle]);
                }
            ImGui::EndTable();
        }
        if (graphTab == 2)
            for (auto const& m : v.memory)
                ImGui::Text("%s    %.2f MiB", m.name.c_str(), double(m.bytes) / (1024 * 1024));
        ImGui::End();
    }
} // namespace Editor
