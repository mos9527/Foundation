#include <Fonts/PlexSansIcon.h>
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    template <typename T>
    static size_t DrawMemoryStatsTable(const char* tableId, Vector<T>& stats)
    {
        size_t totalBytes = 0;
        for (auto const& stat : stats)
            totalBytes += stat.bytes;

        ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
            ImGuiTableFlags_Sortable | ImGuiTableFlags_SizingStretchProp;
        if (ImGui::BeginTable(tableId, 3, flags))
        {
            ImGui::TableSetupColumn("Name");
            ImGui::TableSetupColumn("Usage",
                                    ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortDescending);
            ImGui::TableSetupColumn("Ratio", ImGuiTableColumnFlags_PreferSortDescending);
            ImGui::TableHeadersRow();

            if (ImGuiTableSortSpecs* sortSpecs = ImGui::TableGetSortSpecs(); sortSpecs && sortSpecs->SpecsCount > 0)
            {
                ImGuiTableColumnSortSpecs const& spec = sortSpecs->Specs[0];
                std::sort(stats.begin(), stats.end(),
                          [&](auto const& lhs, auto const& rhs)
                          {
                              int cmp = 0;
                              if (spec.ColumnIndex == 0)
                                  cmp = std::strcmp(lhs.name.c_str(), rhs.name.c_str());
                              else
                                  cmp = lhs.bytes == rhs.bytes ? 0 : (lhs.bytes < rhs.bytes ? -1 : 1);
                              return spec.SortDirection == ImGuiSortDirection_Ascending ? cmp < 0 : cmp > 0;
                          });
            }

            for (auto const& stat : stats)
            {
                float ratio = totalBytes ? static_cast<float>(stat.bytes) / static_cast<float>(totalBytes) : 0.0f;
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(stat.name.c_str());
                ImGui::TableNextColumn();
                ImGui::Text("%.1f MiB", stat.bytes / static_cast<float>(1 << 20u));
                ImGui::TableNextColumn();
                char overlay[32];
                std::snprintf(overlay, sizeof(overlay), "%.1f%%", ratio * 100.0f);
                ImGui::ProgressBar(ratio, ImVec2(-FLT_MIN, 0.0f), overlay);
            }

            ImGui::EndTable();
        }
        return totalBytes;
    }

    static float BytesToMiB(size_t bytes) { return bytes / static_cast<float>(1 << 20u); }

    static void DrawMemoryDistribution(RHIMemoryDistribution const& bytes)
    {
        static constexpr struct
        {
            RHIMemoryCategory category;
            const char* label;
            ImU32 color;
        } segments[] = {
            {RHIMemoryCategory::Textures, "Textures", IM_COL32(155, 64, 71, 255)},
            {RHIMemoryCategory::Geometry, "Geometry", IM_COL32(129, 94, 27, 255)},
            {RHIMemoryCategory::RTAS, "RTAS", IM_COL32(35, 99, 146, 255)},
            {RHIMemoryCategory::Other, "Other", IM_COL32(47, 109, 76, 255)},
        };
        static_assert(std::size(segments) == size_t(RHIMemoryCategory::Count));
        size_t total = 0;
        for (size_t count : bytes)
            total += count;
        ImGui::Text("GPU allocations   %.1f MiB", BytesToMiB(total));
        const ImVec2 start = ImGui::GetCursorScreenPos();
        const ImVec2 size{std::max(1.f, ImGui::GetContentRegionAvail().x), ImGui::GetFrameHeight()};
        ImGui::Dummy(size);
        if (!ImGui::IsItemVisible())
            return;

        auto* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(start, start + size, ImGui::GetColorU32(ImGuiCol_FrameBg));
        size_t cumulative = 0;
        float left = start.x;
        for (auto const& segment : segments)
        {
            const size_t count = bytes[size_t(segment.category)];
            if (!count)
                continue;
            cumulative += count;
            const float right = start.x + size.x * float(double(cumulative) / double(total));
            draw->AddRectFilled({left, start.y}, {right, start.y + size.y}, segment.color);
            char label[64];
            std::snprintf(label, sizeof(label), "%s  %.1f MiB", segment.label, BytesToMiB(count));
            const float room = right - left - 2.f * ImGui::GetStyle().FramePadding.x;
            const char* text = ImGui::CalcTextSize(label).x <= room ? label : segment.label;
            const ImVec2 extent = ImGui::CalcTextSize(text);
            if (extent.x <= room)
                draw->AddText({(left + right - extent.x) * .5f, start.y + (size.y - extent.y) * .5f},
                              IM_COL32_WHITE, text);
            left = right;
        }
        if (ImGui::BeginItemTooltip())
        {
            ImGui::TextUnformatted("Live buffer and image allocations across all heaps");
            ImGui::Separator();
            for (auto const& segment : segments)
            {
                const size_t count = bytes[size_t(segment.category)];
                ImGui::ColorButton(segment.label, ImGui::ColorConvertU32ToFloat4(segment.color),
                                   ImGuiColorEditFlags_NoTooltip, {ImGui::GetTextLineHeight(), ImGui::GetTextLineHeight()});
                ImGui::SameLine();
                ImGui::Text("%s   %.2f MiB   (%.1f%%)", segment.label, BytesToMiB(count),
                            total ? 100.0 * double(count) / double(total) : 0.);
            }
            ImGui::EndTooltip();
        }
    }

    static void DrawGPUScenePageStatsTable(Vector<GPUScene::PagePoolStat>& stats)
    {
        size_t physicalPages = 0, leafTables = 0, liveBytes = 0, retiredBytes = 0, capacityBytes = 0, tableBytes = 0;
        for (auto const& stat : stats)
        {
            physicalPages += stat.physicalPages;
            leafTables += stat.leafTables;
            liveBytes += stat.liveBytes;
            retiredBytes += stat.retiredBytes;
            capacityBytes += stat.capacityBytes;
            tableBytes += stat.pageTableBytes;
        }
        ImGui::TextWrapped("Payload pages: %zu | Address tables: %zu roots + %zu leaves", physicalPages, stats.size(),
                           leafTables);
        ImGui::TextWrapped("Live: %.2f MiB | Retired: %.2f MiB | Reusable: %.2f MiB", BytesToMiB(liveBytes),
                           BytesToMiB(retiredBytes), BytesToMiB(capacityBytes - liveBytes - retiredBytes));
        ImGui::TextWrapped("Payload capacity: %.2f MiB | Page tables: %.1f KiB", BytesToMiB(capacityBytes),
                           tableBytes / 1024.0f);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("Pages stay allocated for reuse. Hover columns for details.");
        ImGui::PopTextWrapPos();

        static constexpr const char* labels[] = {"Pool",    "Pages", "Allocated", "Live",
                                                 "Retired", "Free",  "Tables",    "Fill"};
        static constexpr const char* descriptions[] = {
            "Pool names also prefix GPU buffer debug labels. Each pool has one stable page-table root.",
            "Physical payload buffers, not logical address pages. A large allocation can span several logical pages.",
            "Actual GPU allocation bytes: payload buffers plus the root and leaf tables. Includes allocator padding.",
            "Active suballocations, including upload alignment padding. Excludes retired snapshots.",
            "Superseded upload allocations not yet reclaimed. They may already be GPU-complete; reclamation runs on "
            "updates.",
            "Reusable payload capacity: capacity minus live and retired bytes. Free ranges may be fragmented.",
            "Page-table overhead: the root plus allocated leaf tables. Already included in Allocated and Tracked "
            "Total.",
            "Occupied payload capacity (live + retired). This is utilization of allocated pages, not a fixed scene "
            "budget.",
        };
        ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
            ImGuiTableFlags_Sortable | ImGuiTableFlags_Hideable | ImGuiTableFlags_ScrollX |
            ImGuiTableFlags_SizingFixedFit;
        // ScrollX creates a child region: a zero height consumes the remaining panel space,
        // which may already be exhausted by the preceding profiler sections. Reserve all
        // rows plus the horizontal scrollbar, and let the parent Profiler scroll vertically.
        auto const& style = ImGui::GetStyle();
        float const headerHeight = ImGui::GetTextLineHeight() + style.CellPadding.y * 2.0f;
        float const rowHeight = ImGui::GetFrameHeight() + style.CellPadding.y * 2.0f;
        float const tableHeight =
            headerHeight + rowHeight * static_cast<float>(stats.size()) + style.ScrollbarSize + 2.0f;
        if (!ImGui::BeginTable("##GPUScenePageStatsTable", 8, flags, ImVec2(0.0f, tableHeight)))
            return;
        for (int column = 0; column < 8; ++column)
        {
            ImGuiTableColumnFlags columnFlags = column == 2
                ? ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortDescending
                : ImGuiTableColumnFlags_None;
            ImGui::TableSetupColumn(labels[column], columnFlags);
        }
        ImGui::TableSetupScrollFreeze(1, 1);
        ImGui::TableNextRow(ImGuiTableRowFlags_Headers, headerHeight);
        for (int column = 0; column < 8; ++column)
        {
            if (!ImGui::TableSetColumnIndex(column))
                continue;
            ImGui::TableHeader(labels[column]);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", descriptions[column]);
        }
        if (ImGuiTableSortSpecs* sortSpecs = ImGui::TableGetSortSpecs(); sortSpecs && sortSpecs->SpecsCount > 0)
        {
            auto Value = [](GPUScene::PagePoolStat const& stat, int column) -> double
            {
                switch (column)
                {
                case 1:
                    return static_cast<double>(stat.physicalPages);
                case 2:
                    return static_cast<double>(stat.payloadBytes + stat.pageTableBytes);
                case 3:
                    return static_cast<double>(stat.liveBytes);
                case 4:
                    return static_cast<double>(stat.retiredBytes);
                case 5:
                    return static_cast<double>(stat.capacityBytes - stat.liveBytes - stat.retiredBytes);
                case 6:
                    return static_cast<double>(stat.pageTableBytes);
                case 7:
                    return stat.capacityBytes
                        ? static_cast<double>(stat.liveBytes + stat.retiredBytes) / stat.capacityBytes
                        : 0.0;
                default:
                    return 0.0;
                }
            };
            ImGuiTableColumnSortSpecs const& spec = sortSpecs->Specs[0];
            std::sort(stats.begin(), stats.end(),
                      [&](auto const& lhs, auto const& rhs)
                      {
                          double a = Value(lhs, spec.ColumnIndex), b = Value(rhs, spec.ColumnIndex);
                          int cmp = a < b ? -1 : (a > b ? 1 : 0);
                          if (cmp == 0)
                              cmp = std::strcmp(lhs.name.c_str(), rhs.name.c_str());
                          return spec.SortDirection == ImGuiSortDirection_Ascending ? cmp < 0 : cmp > 0;
                      });
        }

        auto DrawBytes = [](size_t bytes)
        {
            if (bytes >= (1u << 20u))
                ImGui::Text("%.2f MiB", BytesToMiB(bytes));
            else if (bytes >= 1024u)
                ImGui::Text("%.1f KiB", bytes / 1024.0f);
            else
                ImGui::Text("%zu B", bytes);
        };
        for (auto const& stat : stats)
        {
            size_t const occupiedBytes = stat.liveBytes + stat.retiredBytes;
            ImGui::TableNextRow(ImGuiTableRowFlags_None, rowHeight);
            if (ImGui::TableNextColumn())
            {
                ImGui::TextUnformatted(stat.name.c_str());
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("GPU debug labels:\nGPUScene / %s / Page N\nGPUScene / %s / Page Table Root\n"
                                      "GPUScene / %s / Page Table Leaf N",
                                      stat.name.c_str(), stat.name.c_str(), stat.name.c_str());
            }
            if (ImGui::TableNextColumn())
            {
                ImGui::Text("%zu", stat.physicalPages);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%zu physical buffers cover %zu logical pages\nLogical page size: %zu bytes\n"
                                      "1 root + %zu leaf tables",
                                      stat.physicalPages, stat.logicalPages, stat.logicalPageBytes, stat.leafTables);
            }
            if (ImGui::TableNextColumn())
            {
                DrawBytes(stat.payloadBytes + stat.pageTableBytes);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip(
                        "Payload allocation: %.2f MiB\nAddressable capacity: %.2f MiB\nPage tables: %.1f KiB",
                        BytesToMiB(stat.payloadBytes), BytesToMiB(stat.capacityBytes), stat.pageTableBytes / 1024.0f);
            }
            if (ImGui::TableNextColumn())
                DrawBytes(stat.liveBytes);
            if (ImGui::TableNextColumn())
            {
                DrawBytes(stat.retiredBytes);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%zu retired allocations awaiting reclamation (not necessarily still in flight).",
                                      stat.retiredAllocations);
            }
            if (ImGui::TableNextColumn())
                DrawBytes(stat.capacityBytes - occupiedBytes);
            if (ImGui::TableNextColumn())
                ImGui::Text("%.1f KiB", stat.pageTableBytes / 1024.0f);
            if (ImGui::TableNextColumn())
            {
                if (stat.capacityBytes)
                {
                    float fill = static_cast<float>(occupiedBytes) / static_cast<float>(stat.capacityBytes);
                    char overlay[32];
                    std::snprintf(overlay, sizeof(overlay), "%.1f%%", fill * 100.0f);
                    ImGui::ProgressBar(fill, ImVec2(ImGui::GetFontSize() * 5.0f, 0.0f), overlay);
                }
                else
                    ImGui::TextDisabled("No payload");
            }
        }
        ImGui::EndTable();
    }

    static void AppendMemoryFlag(char* buffer, size_t bufferSize, const char* flag)
    {
        size_t len = std::strlen(buffer);
        if (len >= bufferSize - 1)
            return;
        if (len != 0)
        {
            std::snprintf(buffer + len, bufferSize - len, " | ");
            len = std::strlen(buffer);
            if (len >= bufferSize - 1)
                return;
        }
        std::snprintf(buffer + len, bufferSize - len, "%s", flag);
    }

    static const char* MemoryTypeFlagsText(RHIDeviceMemoryTypeStat const& stat, char (&buffer)[128])
    {
        buffer[0] = '\0';
        if (stat.deviceLocal)
            AppendMemoryFlag(buffer, sizeof(buffer), "Device Local");
        if (stat.hostVisible)
            AppendMemoryFlag(buffer, sizeof(buffer), "Host Visible");
        if (stat.hostCoherent)
            AppendMemoryFlag(buffer, sizeof(buffer), "Host Coherent");
        if (stat.hostCached)
            AppendMemoryFlag(buffer, sizeof(buffer), "Host Cached");
        if (stat.lazilyAllocated)
            AppendMemoryFlag(buffer, sizeof(buffer), "Lazy");
        if (stat.protectedMemory)
            AppendMemoryFlag(buffer, sizeof(buffer), "Protected");
        if (buffer[0] == '\0')
            std::snprintf(buffer, sizeof(buffer), "None");
        return buffer;
    }

    static void DrawRHIDeviceHeapStatsTable(RHIDeviceMemoryStats const& stats)
    {
        ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
            ImGuiTableFlags_SizingStretchProp;
        if (!ImGui::BeginTable("##RHIDeviceHeapStatsTable", 8, flags))
            return;

        ImGui::TableSetupColumn("Heap");
        ImGui::TableSetupColumn("Flags");
        ImGui::TableSetupColumn("Size");
        ImGui::TableSetupColumn("Used/Avail");
        ImGui::TableSetupColumn("VAlloc");
        ImGui::TableSetupColumn("VBlocks");
        ImGui::TableSetupColumn("Slack");
        ImGui::TableSetupColumn("Allocs");
        ImGui::TableHeadersRow();

        for (auto const& heap : stats.heaps)
        {
            size_t slack = heap.blockBytes >= heap.allocationBytes ? heap.blockBytes - heap.allocationBytes : 0;
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("%u", heap.heapIndex);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(heap.deviceLocal ? "Device Local" : "Host/System");
            ImGui::TableNextColumn();
            ImGui::Text("%.1f MiB", BytesToMiB(heap.heapSize));
            ImGui::TableNextColumn();
            ImGui::Text("%.1f / %.1f MiB", BytesToMiB(heap.usage), BytesToMiB(heap.budget));
            ImGui::TableNextColumn();
            ImGui::Text("%.1f MiB", BytesToMiB(heap.allocationBytes));
            ImGui::TableNextColumn();
            ImGui::Text("%.1f MiB", BytesToMiB(heap.blockBytes));
            ImGui::TableNextColumn();
            ImGui::Text("%.1f MiB", BytesToMiB(slack));
            ImGui::TableNextColumn();
            ImGui::Text("%u", heap.allocationCount);
        }

        ImGui::EndTable();
    }

    static void DrawRHIDeviceMemoryTypeStatsTable(RHIDeviceMemoryStats const& stats)
    {
        ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
            ImGuiTableFlags_SizingStretchProp;
        if (!ImGui::BeginTable("##RHIDeviceMemoryTypeStatsTable", 10, flags))
            return;

        ImGui::TableSetupColumn("Type");
        ImGui::TableSetupColumn("Heap");
        ImGui::TableSetupColumn("Flags");
        ImGui::TableSetupColumn("VAlloc");
        ImGui::TableSetupColumn("VBlocks");
        ImGui::TableSetupColumn("Slack");
        ImGui::TableSetupColumn("Allocs");
        ImGui::TableSetupColumn("Blocks");
        ImGui::TableSetupColumn("Free");
        ImGui::TableSetupColumn("Max");
        ImGui::TableHeadersRow();

        for (auto const& type : stats.memoryTypes)
        {
            size_t slack = type.blockBytes >= type.allocationBytes ? type.blockBytes - type.allocationBytes : 0;
            char flagText[128];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("%u", type.typeIndex);
            ImGui::TableNextColumn();
            ImGui::Text("%u", type.heapIndex);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(MemoryTypeFlagsText(type, flagText));
            ImGui::TableNextColumn();
            ImGui::Text("%.1f MiB", BytesToMiB(type.allocationBytes));
            ImGui::TableNextColumn();
            ImGui::Text("%.1f MiB", BytesToMiB(type.blockBytes));
            ImGui::TableNextColumn();
            ImGui::Text("%.1f MiB", BytesToMiB(slack));
            ImGui::TableNextColumn();
            ImGui::Text("%u", type.allocationCount);
            ImGui::TableNextColumn();
            ImGui::Text("%u", type.blockCount);
            ImGui::TableNextColumn();
            ImGui::Text("%u", type.unusedRangeCount);
            ImGui::TableNextColumn();
            ImGui::Text("%.1f MiB", BytesToMiB(type.allocationSizeMax));
        }

        ImGui::EndTable();
    }


    void CameraView::DrawTexturePreview()
    {
        if (!ImGui::TreeNode("Texture preview"))
            return;
        if (ImGui::BeginCombo("Texture", previewName.empty() ? "None" : previewName.c_str()))
        {
            if (ImGui::Selectable("None", previewName.empty()) && !previewName.empty())
            {
                previewName.clear();
                rebuild = true;
            }
            for (auto const& t : textures)
                if (CanPreview(t.view->GetTexture()->mDesc) &&
                    ImGui::Selectable(t.name.c_str(), t.name == previewName) && t.name != previewName)
                {
                    previewName = t.name;
                    rebuild = true;
                }
            ImGui::EndCombo();
        }
        if (visible && !rebuild && previewView != kInvalidHandle)
        {
            // Temporal resources alternate physical views each camera frame.
            auto* view = graph->DerefTextureView(previewView);
            auto [it, inserted] = previewImages.try_emplace(view, 0);
            if (inserted)
                it->second = ImGui_ImplFoundation_AddImage(view, ImGuiImplFoundationImageSamplerNearest);
            auto const& d = view->GetTexture()->mDesc;
            float width = std::min(float(d.extent.x), ImGui::GetContentRegionAvail().x);
            ImGui::TextDisabled("%s    %u x %u", format_as(d.format), d.extent.x, d.extent.y);
            ImGui::Image(it->second, {width, width * d.extent.y / d.extent.x});
        }
        ImGui::TreePop();
    }

    void Workspace::DrawMemory(CameraView& v)
    {
        DrawMemoryDistribution(device->QueryMemoryDistribution());
        if (v.graph)
            v.DrawTexturePreview();
        if (ImGui::TreeNodeEx(PSI_SIGNAL " Device", ImGuiTreeNodeFlags_DefaultOpen))
        {
            {
                size_t used, budget;
                device->QueryBudget(RHIDeviceHeapType::Local, used, budget);
                size_t blockBytes, allocationBytes;
                device->QueryAllocationStats(blockBytes, allocationBytes);
                static String name;
                if (name.empty())
                    name = device->QueryDeviceString();
                ImGui::Text("%s", name.c_str());
                ImGui::Text("GPU Memory Usage: %.1f MiB / %.1f MiB", BytesToMiB(used), BytesToMiB(budget));
                ImGui::Text("GPU Heap: %.1f MiB, Blocks: %.1f MiB, Slack: %.1f MiB", BytesToMiB(allocationBytes),
                            BytesToMiB(blockBytes),
                            BytesToMiB(blockBytes >= allocationBytes ? blockBytes - allocationBytes : 0));
            }
            {
                Allocator* scratch = GLOBAL_ALLOC;
                RHIDeviceMemoryStats memoryStats(scratch);
                device->QueryMemoryStats(memoryStats);
                ImGui::Text("VMA Total: %.1f MiB alloc, %.1f MiB blocks, %u allocations",
                            BytesToMiB(memoryStats.total.allocationBytes), BytesToMiB(memoryStats.total.blockBytes),
                            memoryStats.total.allocationCount);
                if (ImGui::TreeNodeEx("VMA Heaps", ImGuiTreeNodeFlags_DefaultOpen))
                {
                    DrawRHIDeviceHeapStatsTable(memoryStats);
                    ImGui::TreePop();
                }
                if (ImGui::TreeNodeEx("VMA Memory Types", ImGuiTreeNodeFlags_DefaultOpen))
                {
                    DrawRHIDeviceMemoryTypeStatsTable(memoryStats);
                    ImGui::TreePop();
                }
            }
            ImGui::TreePop();
        }
        if (ImGui::TreeNodeEx(PSI_SITEMAP " GPU Scene", ImGuiTreeNodeFlags_DefaultOpen))
        {
            if (scene->gpu)
            {
                Allocator* scratch = GLOBAL_ALLOC;
                Vector<GPUScene::MemoryStat> stats(scratch);
                Vector<GPUScene::PagePoolStat> pages(scratch);
                scene->gpu->DbgGetMemoryStatistics(stats, &pages);
                size_t totalBytes = 0;
                for (auto const& stat : stats)
                    totalBytes += stat.bytes;
                ImGui::Text("Tracked Total: %.2f MiB", BytesToMiB(totalBytes));
                if (ImGui::TreeNodeEx("Buffer Pages", ImGuiTreeNodeFlags_DefaultOpen))
                {
                    DrawGPUScenePageStatsTable(pages);
                    ImGui::TreePop();
                }
                if (ImGui::TreeNode("Allocation Breakdown"))
                {
                    DrawMemoryStatsTable("##GPUSceneMemoryTable", stats);
                    ImGui::TreePop();
                }
            }
            ImGui::TreePop();
        }
        if (ImGui::TreeNodeEx(PSI_PICTURE " Render Graph", ImGuiTreeNodeFlags_DefaultOpen))
        {
            if (v.graph)
            {
                size_t totalBytes = DrawMemoryStatsTable("##RenderGraphMemoryTable", v.memory);
                ImGui::Text("Renderer-Owned Total: %.1f MiB", totalBytes / static_cast<float>(1 << 20u));
            }
            ImGui::TreePop();
        }
    }

    void CameraView::DrawProfiler()
    {
        if (ImGui::Button(profilePaused ? "Resume" : "Pause"))
            profilePaused = !profilePaused;
        ImGui::SameLine();
        if (ImGui::Button("Clear history"))
            historyCount = historyIndex = 0;
        ImGui::SameLine();
        ImGui::Text("CPU frame %.2f ms    Camera GPU %.2f ms", frameCPU, frameGPU);
        if (frameGPU <= 0)
        {
            ImGui::TextDisabled("Waiting for GPU timestamps");
            return;
        }
        Vector<PassHandle> ordered(GLOBAL_ALLOC);
        for (auto const& p : passes)
            if (p.used && p.handle < profile.size() && profile[p.handle].end > profile[p.handle].start)
                ordered.push_back(p.handle);
        std::sort(ordered.begin(), ordered.end(), [&](auto a, auto b)
                  { return profile[a].start == profile[b].start ? a < b : profile[a].start < profile[b].start; });
        auto details = [&](PassHandle h)
        {
            auto const& p = profile[h];
            ImGui::BeginTooltip();
            ImGui::Text("%s    %.3f ms", passes[h].name.data(), p.end - p.start);
            if (historyCount)
            {
                auto hist = p.history;
                std::sort(hist.begin(), hist.begin() + historyCount);
                float mean = 0, variance = 0;
                constexpr int binCount = 64;
                Array<float, binCount> bins{};
                float lo = hist[0], hi = hist[historyCount - 1];
                for (int i = 0; i < historyCount; ++i)
                {
                    mean += hist[i] / historyCount;
                    int bin = hi == lo ? 0 : int((hist[i] - lo) / (hi - lo) * binCount);
                    ++bins[std::min(bin, binCount - 1)];
                }
                for (int i = 0; i < historyCount; ++i)
                    variance += (hist[i] - mean) * (hist[i] - mean) / historyCount;
                ImGui::Text("%d frames    mean %.3f    median %.3f    SD %.3f ms", historyCount, mean,
                            hist[historyCount / 2], std::sqrt(variance));
                ImGui::PlotHistogram("##distribution", bins.data(), int(bins.size()), 0, nullptr, 0, FLT_MAX,
                                     {UI::Pixels(260), UI::Pixels(68)});
                ImGui::Text("%.3f - %.3f ms", lo, hi);
            }
            ImGui::EndTooltip();
        };
        float width = std::max(1.f, ImGui::GetContentRegionAvail().x), row = ImGui::GetFrameHeight();
        ImGui::TextDisabled("0 ms");
        ImGui::SameLine();
        bool expanded = ImGui::TreeNodeEx("Overlap lanes", ImGuiTreeNodeFlags_NoTreePushOnOpen);
        ImGui::SameLine();
        auto endLabel = Format("{:.2f} ms", frameGPU);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                             std::max(0.f, ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(endLabel.c_str()).x));
        ImGui::TextDisabled("%s", endLabel.c_str());

        auto origin = ImGui::GetCursorScreenPos();
        auto* draw = ImGui::GetWindowDrawList();
        Vector<float> laneEnd(GLOBAL_ALLOC);
        laneEnd.push_back(0.f);
        PassHandle hoveredPass = kInvalidHandle;
        for (PassHandle h : ordered)
        {
            auto const& p = profile[h];
            size_t lane = 0;
            while (expanded && lane < laneEnd.size() && laneEnd[lane] > p.start)
                ++lane;
            if (lane == laneEnd.size())
                laneEnd.push_back(0.f);
            // In the single-row overview, draw only the part of the pass still uncovered.
            float start = std::max(p.start, laneEnd[lane]);
            if (start >= p.end)
                continue;
            laneEnd[lane] = p.end;
            ImVec2 a{origin.x + width * start / frameGPU, origin.y + lane * row};
            ImVec2 b{std::max(a.x + 1, origin.x + width * p.end / frameGPU), a.y + row - 1};
            draw->AddRectFilled(a, b,
                                ImGui::GetColorU32(passes[h].queue == RHIDeviceQueueType::Graphics
                                                       ? ImGuiCol_Header
                                                       : ImGuiCol_PlotLines));
            if (b.x - a.x >= UI::Pixels(18))
            {
                draw->PushClipRect(a, b, true);
                draw->AddText(a, ImGui::GetColorU32(ImGuiCol_Text), passes[h].name.data());
                draw->PopClipRect();
            }
            if (ImGui::IsMouseHoveringRect(a, b))
                hoveredPass = h;
        }
        ImGui::Dummy({width, laneEnd.size() * row});
        if (hoveredPass != kInvalidHandle && ImGui::IsItemHovered())
            details(hoveredPass);
        if (ImGui::BeginTable("Pass timings", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable))
        {
            ImGui::TableSetupColumn("Pass");
            ImGui::TableSetupColumn("GPU time");
            ImGui::TableSetupColumn("Frame share");
            ImGui::TableHeadersRow();
            for (auto h : ordered)
            {
                auto const& p = profile[h];
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(passes[h].name.data());
                if (ImGui::IsItemHovered())
                    details(h);
                ImGui::TableNextColumn();
                ImGui::Text("%.3f ms", p.end - p.start);
                ImGui::TableNextColumn();
                ImGui::ProgressBar((p.end - p.start) / frameGPU, {-1, 0});
            }
            ImGui::EndTable();
        }
    }
} // namespace Editor
