#include "Style.hpp"
#include "View.hpp"

namespace Editor
{
    namespace
    {
        using Layout = CameraView::ProfileLayout;

        String SizeLabel(uint64_t bytes)
        {
            if (bytes >= 1 << 20)
                return Format("{:.1f} MiB", double(bytes) / (1 << 20));
            if (bytes >= 1024)
                return Format("{:.1f} KiB", double(bytes) / 1024);
            return Format("{} B", bytes);
        }
    } // namespace

    void CameraView::ProfileLayout::Build(Renderer& graph, Span<const Renderer::DebugGraphNode> passes)
    {
        const auto all = graph.GetTrackedResources();
        tracks.resize(all.size());
        for (auto const& p : passes)
            if (p.used)
            {
                order.push_back(p.handle);
                hasCompute |= p.queue == RHIDeviceQueueType::Compute;
            }
        Ranges::sort(order, {}, [&](PassHandle h) { return passes[h].ord; });

        // Edges miss first writes and imported reads. Coalesce all declared subresources per pass.
        for (auto h : order)
        {
            auto const& pass = graph.GetTrackedPass(h);
            auto record = [&](auto const& usages)
            {
                for (auto const& usage : usages)
                {
                    auto& uses = tracks[std::get<0>(usage)].uses;
                    if (uses.empty() || uses.back().ord != pass.ord)
                        uses.push_back({pass.ord, {}});
                    uses.back().access |= std::get<1>(usage);
                }
            };
            record(pass.textureUsages);
            record(pass.bufferUsages);
            record(pass.asUsages);
        }

        for (auto const& resource : all)
        {
            auto& track = tracks[resource.handle];
            if (track.uses.empty())
                continue;
            resources.push_back(resource.handle);
            track.begin = resource.temporalFramesAgo ? 0 : track.uses.front().ord;
            track.end = resource.temporalFamily != kInvalidHandle && !resource.temporalFramesAgo
                ? order.size()
                : track.uses.back().ord + 1;
            auto const& placement = resource.placement;
            track.sizeLabel = placement.owner == kInvalidHandle ? String("External") : SizeLabel(placement.bytes);
        }
        Ranges::sort(resources,
                     [&](auto a, auto b)
                     {
                         auto const& x = tracks[a];
                         auto const& y = tracks[b];
                         if (x.begin != y.begin)
                             return x.begin < y.begin;
                         return x.end != y.end ? x.end > y.end : a < b;
                     });
        for (auto h : resources)
        {
            const auto owner = all[h].placement.owner;
            if (owner != kInvalidHandle && all[h].aliasesMemory)
                tracks[owner].occupants.push_back(h);
        }
        for (auto h : resources)
        {
            const auto owner = all[h].placement.owner;
            if (owner == kInvalidHandle)
                external.push_back(h);
            // The other history slot can have alias barriers without an in-frame borrower.
            else if (tracks[owner].occupants.size() < 2)
                unshared.push_back(h);
            else if (h == owner)
                sharedBlocks.push_back(owner);
        }
        auto bySize = [&](auto a, auto b)
        {
            auto x = all[a].placement.bytes, y = all[b].placement.bytes;
            return x != y ? x > y : a < b;
        };
        Ranges::sort(sharedBlocks, bySize);
        Ranges::sort(unshared, bySize);
    }

    void CameraView::UpdateProfile()
    {
        float ns{};
        Span<const uint64_t> starts;
        const auto ticks = graph->DbgProfilePassTiming(graph->GetSync(), ns, &starts);
        if (ticks.empty())
            return;

        // Keep the camera and timeline anchored to the original outer timestamps.
        uint64_t first = UINT64_MAX, last = 0;
        for (auto h : profileLayout.order)
        {
            const uint64_t a = ticks[2 * h], b = ticks[2 * h + 1];
            if (a && b > a)
            {
                first = std::min(first, a);
                last = std::max(last, b);
            }
        }
        if (last <= first)
            return;

        auto ms = [&](uint64_t tick) { return float(double(tick - first) * ns * 1e-6); };
        frameGPU = ms(last);
        frameCPU = ImGui::GetIO().DeltaTime * 1000.f;
        profile.resize(passes.size());
        float queueEnd[2]{-1, -1};
        for (auto h : profileLayout.order)
        {
            auto& p = profile[h];
            const uint64_t a = ticks[2 * h], b = ticks[2 * h + 1];
            p.start = p.end = 0;
            p.commandStart = p.queueGap = -1;
            if (a && b > a)
            {
                p.start = ms(a);
                p.end = ms(b);
                // Semaphore waits can also delay the entry marker. Keep this gap outside the pass.
                auto& tail = queueEnd[passes[h].queue == RHIDeviceQueueType::Compute];
                if (tail >= 0)
                    p.queueGap = std::max(0.f, p.start - tail);
                tail = std::max(tail, p.end);
                if (h < starts.size() && a <= starts[h] && starts[h] <= b)
                    p.commandStart = ms(starts[h]);
            }
            // A missing marker is not a zero-cost sample.
            p.history[historyIndex] = p.Split() ? p.CommandsMS() : -1;
        }
        const int capacity = int(profile.front().history.size());
        historyIndex = (historyIndex + 1) % capacity;
        historyCount = std::min(historyCount + 1, capacity);
    }

    namespace
    {
        ImU32 QueueColor(RHIDeviceQueueType queue)
        {
            return queue == RHIDeviceQueueType::Graphics ? IM_COL32(141, 88, 43, 255) : IM_COL32(39, 111, 113, 255);
        }

        constexpr ImU32 setupColor = IM_COL32(83, 91, 106, 255);

        // Report one observed overlap, never sum intervals or subtract them from the pass.
        struct Overlap
        {
            PassHandle other{kInvalidHandle};
            float ms{};
        };

        Overlap LargestOverlap(CameraView const& view, PassHandle h)
        {
            Overlap result;
            auto const& p = view.profile[h];
            if (view.profileLayout.hasCompute && p.Split())
                for (auto k : view.profileLayout.order)
                {
                    auto const& other = view.profile[k];
                    if (view.passes[k].queue == view.passes[h].queue || !other.Split())
                        continue;
                    float duration = std::min(p.end, other.end) - std::max(p.commandStart, other.commandStart);
                    if (duration > result.ms)
                        result = {k, duration};
                }
            return result;
        }

        void PassTooltip(CameraView const& view, PassHandle h)
        {
            auto const& node = view.passes[h];
            const bool graphics = node.queue == RHIDeviceQueueType::Graphics;
            ImGui::BeginTooltip();
            ImGui::Text("#%zu   %s", node.ord, node.name.data());
            ImGui::TextDisabled("%s   /   Group %d   /   Signal %llu", graphics ? "Graphics" : "Async compute",
                                node.groupIndex, node.signalOrdinal);
            if (node.waitOrdinal)
                ImGui::TextDisabled("Group waits for %s signal %llu", graphics ? "compute" : "graphics", node.waitOrdinal);
            if (h >= view.profile.size() || !view.profile[h].Timed())
            {
                ImGui::TextDisabled("No GPU timestamp");
                ImGui::EndTooltip();
                return;
            }
            auto const& p = view.profile[h];
            if (p.queueGap >= 0)
                ImGui::TextDisabled("Gap since previous pass on this queue   %.3f ms", p.queueGap);
            ImGui::Text("Total   %.3f ms    (%.3f - %.3f ms)", p.TotalMS(), p.start, p.end);
            if (!p.Split())
            {
                ImGui::TextDisabled("No post-transition timestamp");
                ImGui::EndTooltip();
                return;
            }
            ImGui::Text("Setup   %.3f ms    Commands   %.3f ms", p.SetupMS(), p.CommandsMS());
            if (auto overlap = LargestOverlap(view, h); overlap.other != kInvalidHandle)
            {
                auto const& other = view.passes[overlap.other];
                ImGui::Text("Largest overlap   %.3f ms with #%zu %s", overlap.ms, other.ord, other.name.data());
            }
            auto hist = p.history;
            const auto end = std::remove(hist.begin(), hist.begin() + view.historyCount, -1.f);
            if (const int historyCount = int(end - hist.begin()))
            {
                std::sort(hist.begin(), end);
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
                const float median = .5f * (hist[(historyCount - 1) / 2] + hist[historyCount / 2]);
                ImGui::Text("Commands   %d frames    mean %.3f    median %.3f    SD %.3f ms",
                            historyCount, mean, median, std::sqrt(variance));
                ImGui::PlotHistogram("##distribution", bins.data(), int(bins.size()), 0, nullptr, 0, FLT_MAX,
                                     {UI::Pixels(260), UI::Pixels(68)});
                ImGui::Text("%.3f - %.3f ms", lo, hi);
            }
            ImGui::EndTooltip();
        }

        auto TimedPasses(CameraView const& view)
        {
            return view.profileLayout.order |
                std::views::filter([&view](PassHandle h)
                                   { return h < view.profile.size() && view.profile[h].Timed(); });
        }

        String TimingCSV(CameraView const& view)
        {
            String csv = "Order,Pass,GPU time (ms),Frame share (%),Queue,Start (ms),End (ms),"
                         "CPU frame (ms),Camera GPU (ms),Setup (ms),Command start (ms),Commands (ms),"
                         "Largest overlap (ms),Overlapping order,Group,Signal,Group wait signal,Queue gap (ms),"
                         "Commands / frame (%)\r\n";
            for (auto h : TimedPasses(view))
            {
                auto const& pass = view.passes[h];
                auto const& p = view.profile[h];
                const float duration = p.TotalMS();
                const char* queue = pass.queue == RHIDeviceQueueType::Graphics ? "Graphics" : "Async compute";
                fmt::format_to(std::back_inserter(csv), "{},\"", pass.ord);
                for (char c : pass.name)
                {
                    if (c == '"')
                        csv += '"';
                    csv += c;
                }
                // The original columns continue to describe the full interval.
                fmt::format_to(std::back_inserter(csv), "\",{:.6f},{:.4f},{},{:.6f},{:.6f},{:.6f},{:.6f},", duration,
                               duration / view.frameGPU * 100, queue, p.start, p.end, view.frameCPU, view.frameGPU);
                if (p.Split())
                {
                    const auto overlap = LargestOverlap(view, h);
                    fmt::format_to(std::back_inserter(csv), "{:.6f},{:.6f},{:.6f},{:.6f},", p.SetupMS(),
                                   p.commandStart, p.CommandsMS(), overlap.ms);
                    if (overlap.other != kInvalidHandle)
                        fmt::format_to(std::back_inserter(csv), "{}", view.passes[overlap.other].ord);
                }
                else
                    csv += ",,,,";
                fmt::format_to(std::back_inserter(csv), ",{},{},{},", pass.groupIndex, pass.signalOrdinal,
                               pass.waitOrdinal);
                if (p.queueGap >= 0)
                    fmt::format_to(std::back_inserter(csv), "{:.6f}", p.queueGap);
                csv += ',';
                if (p.Split())
                    fmt::format_to(std::back_inserter(csv), "{:.4f}", p.CommandsMS() / view.frameGPU * 100);
                csv += "\r\n";
            }
            return csv;
        }

        void DrawTimings(CameraView const& view)
        {
            const float frameGPU = view.frameGPU;
            auto const& profile = view.profile;
            auto const& passes = view.passes;
            Vector<PassHandle> ordered(GLOBAL_ALLOC);
            for (auto h : TimedPasses(view))
                ordered.push_back(h);
            std::sort(ordered.begin(), ordered.end(), [&](auto a, auto b)
                      { return profile[a].start == profile[b].start ? a < b : profile[a].start < profile[b].start; });
            float width = std::max(1.f, ImGui::GetContentRegionAvail().x), row = ImGui::GetFrameHeight();
            ImGui::TextDisabled("0 ms");
            ImGui::SameLine();
            bool expanded = ImGui::TreeNodeEx("Queue lanes", ImGuiTreeNodeFlags_NoTreePushOnOpen |
                                                               ImGuiTreeNodeFlags_DefaultOpen);
            auto legend = [](ImU32 color, const char* label, const char* tip)
            {
                ImGui::SameLine();
                auto pos = ImGui::GetCursorScreenPos();
                const float side = UI::Pixels(9);
                pos.y += (ImGui::GetTextLineHeight() - side) * .5f;
                ImGui::GetWindowDrawList()->AddRectFilled(pos, {pos.x + side, pos.y + side}, color);
                ImGui::Dummy({side, side});
                ImGui::SameLine(0, UI::Pixels(4));
                ImGui::TextDisabled("%s", label);
                ImGui::SetItemTooltip("%s", tip);
            };
            if (width > UI::Pixels(420))
            {
                legend(setupColor, "Setup",
                       "Entry to the post-transition marker. Can include barriers, waits and earlier work.");
                legend(QueueColor(RHIDeviceQueueType::Graphics), "Graphics", "Graphics queue commands");
                if (view.profileLayout.hasCompute)
                    legend(QueueColor(RHIDeviceQueueType::Compute), "Compute", "Async compute queue commands");
            }
            ImGui::SameLine();
            auto endLabel = Format("{:.2f} ms", frameGPU);
            ImGui::SetCursorPosX(
                ImGui::GetCursorPosX() +
                std::max(0.f, ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(endLabel.c_str()).x));
            ImGui::TextDisabled("%s", endLabel.c_str());

            auto origin = ImGui::GetCursorScreenPos();
            auto* draw = ImGui::GetWindowDrawList();
            const bool twoQueues = expanded && view.profileLayout.hasCompute;
            float laneEnd[2]{};
            PassHandle hoveredPass = kInvalidHandle;
            for (PassHandle h : ordered)
            {
                auto const& p = profile[h];
                const int lane = twoQueues && passes[h].queue == RHIDeviceQueueType::Compute;
                // A subsequent pass can enter the pipeline before its predecessor finishes.
                float start = std::max(p.start, laneEnd[lane]);
                if (start >= p.end)
                    continue;
                laneEnd[lane] = p.end;
                ImVec2 a{origin.x + width * start / frameGPU, origin.y + lane * row};
                ImVec2 b{std::max(a.x + 1, origin.x + width * p.end / frameGPU), a.y + row - 1};
                const float boundary = p.Split() ? origin.x + width * p.commandStart / frameGPU : b.x;
                const float split = std::clamp(boundary, a.x, b.x);
                if (split > a.x)
                    draw->AddRectFilled(a, {split, b.y}, setupColor);
                if (split < b.x)
                    draw->AddRectFilled({split, a.y}, b, QueueColor(passes[h].queue));
                if (b.x - a.x >= UI::Pixels(18))
                {
                    draw->PushClipRect(a, b, true);
                    draw->AddText(a, ImGui::GetColorU32(ImGuiCol_Text), passes[h].name.data());
                    draw->PopClipRect();
                }
                if (ImGui::IsMouseHoveringRect(a, b))
                    hoveredPass = h;
            }
            ImGui::Dummy({width, twoQueues ? row * 2 : row});
            if (hoveredPass != kInvalidHandle && ImGui::IsItemHovered())
                PassTooltip(view, hoveredPass);
            constexpr auto flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY |
                                   ImGuiTableFlags_ScrollX | ImGuiTableFlags_SizingStretchProp;
            const float inner = std::max(width - ImGui::GetStyle().ScrollbarSize, UI::Pixels(910));
            if (ImGui::BeginTable("Pass timings", 6, flags, {0, 0}, inner))
            {
                ImGui::TableSetupScrollFreeze(1, 1);
                ImGui::TableSetupColumn("Pass", ImGuiTableColumnFlags_WidthStretch, 3);
                ImGui::TableSetupColumn("Commands", ImGuiTableColumnFlags_WidthFixed, UI::Pixels(94));
                ImGui::TableSetupColumn("Setup", ImGuiTableColumnFlags_WidthFixed, UI::Pixels(80));
                ImGui::TableSetupColumn("Total", ImGuiTableColumnFlags_WidthFixed, UI::Pixels(80));
                ImGui::TableSetupColumn("Largest overlap", ImGuiTableColumnFlags_WidthFixed, UI::Pixels(138));
                ImGui::TableSetupColumn("Commands / frame", ImGuiTableColumnFlags_WidthStretch, 2);
                ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
                auto header = [](const char* tip)
                {
                    ImGui::TableNextColumn();
                    ImGui::TableHeader(ImGui::TableGetColumnName());
                    ImGui::SetItemTooltip("%s", tip);
                };
                header("Pass number and name in submission order");
                header("Post-transition marker to pass end. Includes any remaining stalls and contention.");
                header("Entry to the post-transition marker. Can include graph barriers, waits and earlier work.");
                header("Full interval from pass entry to end. Intervals may overlap.");
                header("Longest overlap with one other-queue command interval. Overlap does not measure wait time.");
                header("Command duration divided by camera GPU time. Shares may overlap.");
                for (auto h : TimedPasses(view))
                {
                    auto const& p = profile[h];
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::Text("#%zu   %s", passes[h].ord, passes[h].name.data());
                    if (ImGui::IsItemHovered())
                        PassTooltip(view, h);
                    ImGui::TableNextColumn();
                    if (p.Split())
                        ImGui::Text("%.3f ms", p.CommandsMS());
                    else
                        ImGui::TextDisabled("-");
                    if (ImGui::IsItemHovered())
                        PassTooltip(view, h);
                    ImGui::TableNextColumn();
                    if (p.Split())
                        ImGui::TextDisabled("%.3f ms", p.SetupMS());
                    else
                        ImGui::TextDisabled("-");
                    ImGui::TableNextColumn();
                    ImGui::Text("%.3f ms", p.TotalMS());
                    if (ImGui::TableNextColumn())
                    {
                        if (auto overlap = LargestOverlap(view, h); overlap.ms >= .0005f)
                        {
                            auto const& other = passes[overlap.other];
                            ImGui::Text("%.3f ms  #%zu", overlap.ms, other.ord);
                            ImGui::SetItemTooltip("%s", other.name.data());
                        }
                        else
                            ImGui::TextDisabled("-");
                    }
                    if (ImGui::TableNextColumn() && p.Split())
                        ImGui::ProgressBar(p.CommandsMS() / frameGPU, {-1, 0});
                }
                ImGui::EndTable();
            }
        }

        constexpr auto writeMask = kAllShaderWrites | RHIResourceAccessBits::AccelerationStructureWrite;

        void ResourceTooltip(CameraView const& view, ResourceHandle h, size_t ord)
        {
            auto const& layout = view.profileLayout;
            auto const& track = layout.tracks[h];
            auto all = view.graph->GetTrackedResources();
            auto const& resource = all[h];
            auto const& range = resource.placement;
            const bool texture = resource.desc.GetIf<RHITextureDesc>() || resource.desc.GetIf<RHITexture*>();
            const bool buffer = resource.desc.GetIf<RHIBufferDesc>() || resource.desc.GetIf<RHIBuffer*>();
            ImGui::BeginTooltip();
            ImGui::Text("%s   #%zu", resource.name.c_str(), h);
            ImGui::TextDisabled("%s   /   %s",
                                texture      ? "Texture"
                                    : buffer ? "Buffer"
                                             : "Acceleration structure",
                                track.sizeLabel.c_str());
            if (resource.temporalFamily != kInvalidHandle)
                ImGui::TextUnformatted(resource.temporalFramesAgo ? "Previous   /   Held from frame entry"
                                                                  : "Current   /   Held through frame exit");
            else if (resource.Alternates())
                ImGui::TextUnformatted("Scratch   /   Rotates with history");
            else if (resource.persistent)
                ImGui::TextUnformatted("Persistent");
            auto passName = [&](size_t i) { return view.passes[layout.order[i]].name.data(); };
            const size_t first = track.uses.front().ord, last = track.uses.back().ord;
            ImGui::Text("First   #%zu   %s", first, passName(first));
            ImGui::Text("Last    #%zu   %s", last, passName(last));
            for (auto const& use : track.uses)
                if (use.ord == ord)
                {
                    const bool write = use.access & writeMask;
                    const bool read = use.access & ~writeMask;
                    ImGui::TextColored(ImGui::GetStyleColorVec4(write ? ImGuiCol_PlotHistogram : ImGuiCol_PlotLines),
                                       "%s   #%zu   %s", write ? (read ? "Read/write" : "Write") : "Read", ord,
                                       passName(ord));
                }
            if (range.owner != kInvalidHandle)
            {
                ImGui::Separator();
                ImGui::Text("Allocation #%zu   %s", range.owner, all[range.owner].name.c_str());
                ImGui::TextDisabled("Offset %llu B    Size %llu B", range.offset, range.bytes);
                size_t count = 0;
                for (auto other : layout.tracks[range.owner].occupants)
                    if (other != h && range.OverlapsBytes(all[other].placement))
                    {
                        if (!count)
                            ImGui::TextUnformatted("Overlapping byte ranges");
                        if (++count <= 6)
                            ImGui::BulletText("%s", all[other].name.c_str());
                    }
                if (count > 6)
                    ImGui::TextDisabled("+ %zu more", count - 6);
            }
            ImGui::EndTooltip();
        }

        // Columns share one pass axis even when GPU timestamps are unavailable or arrive out of order.
        struct Timeline
        {
            CameraView& view;
            Layout& layout = view.profileLayout;
            Span<const TrackedResource> all = view.graph->GetTrackedResources();
            float row = ImGui::GetFrameHeight();
            float step{};
            size_t cursor{kInvalidHandle};
            bool labelHovered{};
            ImU32 text = ImGui::GetColorU32(ImGuiCol_Text);
            ImU32 muted = ImGui::GetColorU32(ImGuiCol_TextDisabled);
            ImU32 amber = ImGui::GetColorU32(ImGuiCol_PlotHistogram);
            ImU32 teal = ImGui::GetColorU32(ImGuiCol_PlotLines);

            void Label(ImVec2 pos, float width, const char* label, ImU32 color) const
            {
                if (width < UI::Pixels(10))
                    return;
                const ImVec4 clip{pos.x, pos.y, pos.x + width - 2, pos.y + row};
                ImGui::GetWindowDrawList()->AddText(nullptr, 0,
                                                    {pos.x + UI::Pixels(4), pos.y + (row - ImGui::GetFontSize()) * .5f},
                                                    color, label, nullptr, 0, &clip);
            }

            void Header()
            {
                const float height = row * (layout.hasCompute ? 3 : 2);
                ImGui::TableNextRow(ImGuiTableRowFlags_Headers, height);
                ImGui::TableNextColumn();
                auto pos = ImGui::GetCursorScreenPos();
                float width = ImGui::GetContentRegionAvail().x;
                Label(pos, width, "Execution groups", muted);
                Label({pos.x, pos.y + row}, width, "Graphics", amber);
                if (layout.hasCompute)
                    Label({pos.x, pos.y + 2 * row}, width, "Async compute", teal);
                ImGui::TableNextColumn();
                pos = ImGui::GetCursorScreenPos();
                width = std::max(1.f, ImGui::GetContentRegionAvail().x);
                step = width / layout.order.size();
                ImGui::Dummy({width, height});
                const auto mouse = ImGui::GetMousePos();
                auto* draw = ImGui::GetWindowDrawList();
                // Only test X here. A frozen header and the rows below have different Y clip ranges.
                if (ImGui::IsWindowHovered() && mouse.x >= std::max(pos.x, draw->GetClipRectMin().x) &&
                    mouse.x < std::min(pos.x + width, draw->GetClipRectMax().x))
                    cursor = std::min(size_t((mouse.x - pos.x) / step), layout.order.size() - 1);

                size_t groupBegin = 0;
                for (auto h : layout.order)
                {
                    auto const& pass = view.passes[h];
                    const bool graphics = pass.queue == RHIDeviceQueueType::Graphics;
                    const size_t i = pass.ord;
                    const float x = pos.x + i * step, right = pos.x + (i + 1) * step;
                    if (i + 1 == layout.order.size() || view.passes[layout.order[i + 1]].groupIndex != pass.groupIndex)
                    {
                        const float start = pos.x + groupBegin * step;
                        const ImVec2 a{start, pos.y}, b{right - 1, pos.y + row - 1};
                        draw->AddRectFilled(a, b, ImGui::GetColorU32(ImGuiCol_FrameBg));
                        if (pass.waitOrdinal)
                            draw->AddRectFilled(a, {std::min(start + UI::Pixels(2), b.x), b.y},
                                                graphics ? teal : amber);
                        if (right - start > UI::Pixels(22))
                        {
                            const char* queue = graphics ? "G" : "C";
                            auto label = i > groupBegin && right - start >= UI::Pixels(110)
                                ? Format("{}{}    #{} - #{}", queue, pass.signalOrdinal, groupBegin, i)
                                : Format("{}{}", queue, pass.signalOrdinal);
                            Label(a, b.x - a.x, label.c_str(), graphics ? amber : teal);
                        }
                        groupBegin = i + 1;
                    }
                    const ImVec2 a{x, pos.y + (graphics ? row : 2 * row)},
                        b{right - std::min(1.f, step * .1f), a.y + row - 1};
                    draw->AddRectFilled(a, b, QueueColor(pass.queue));
                    if (step >= UI::Pixels(23))
                    {
                        if (ImGui::CalcTextSize(pass.name.data()).x + UI::Pixels(6) <= step)
                            Label(a, step, pass.name.data(), text);
                        else
                            Label(a, step, Format("#{}", i).c_str(), text);
                    }
                    if (layout.selectedPass == h || cursor == i)
                        draw->AddRect(a, b, text);
                    if (cursor == i && ImGui::IsItemHovered() &&
                        (mouse.y < pos.y + row || ImGui::IsMouseHoveringRect(a, b)))
                    {
                        PassTooltip(view, h);
                        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                        {
                            layout.selectedPass = layout.selectedPass == h ? kInvalidHandle : h;
                            layout.selectedResource = kInvalidHandle;
                        }
                    }
                }
                if (layout.selectedResource != kInvalidHandle)
                    for (auto const& use : layout.tracks[layout.selectedResource].uses)
                    {
                        const bool graphics = view.passes[layout.order[use.ord]].queue == RHIDeviceQueueType::Graphics;
                        const float y = pos.y + (graphics ? 2 : 3) * row;
                        draw->AddRectFilled({pos.x + use.ord * step, y - UI::Pixels(3)},
                                            {pos.x + (use.ord + 1) * step, y}, text);
                    }
            }

            // Return the plot origin. Keep the name and size visible when the pass axis scrolls.
            ImVec2 Row(const char* name, const char* size, float height, ImU32 color,
                       ResourceHandle owner = kInvalidHandle)
            {
                ImGui::TableNextRow(ImGuiTableRowFlags_None, height);
                ImGui::TableNextColumn();
                auto pos = ImGui::GetCursorScreenPos();
                float width = ImGui::GetContentRegionAvail().x;
                labelHovered =
                    ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(pos, {pos.x + width, pos.y + height});
                if (ImGui::IsRectVisible({width, height}))
                {
                    if (owner != kInvalidHandle)
                    {
                        Label({pos.x, pos.y + row}, width, all[owner].name.c_str(), muted);
                        auto summary = Format("{} occupants{}", layout.tracks[owner].occupants.size(),
                                              all[owner].Alternates() ? "    /    Rotating history" : "");
                        Label({pos.x, pos.y + 2 * row}, width, summary.c_str(), muted);
                    }
                    float suffix = ImGui::CalcTextSize(size).x + UI::Pixels(10);
                    if (width > suffix * 2)
                    {
                        width -= suffix;
                        Label({pos.x + width, pos.y}, suffix, size, muted);
                    }
                    Label(pos, width, name, color);
                }
                ImGui::TableNextColumn();
                return ImGui::GetCursorScreenPos();
            }

            ImU32 Color(ResourceHandle h) const
            {
                const auto owner = all[h].placement.owner;
                if (owner == kInvalidHandle)
                    return IM_COL32(65, 74, 85, 255);
                if (layout.tracks[owner].occupants.size() < 2)
                    return IM_COL32(55, 86, 115, 255);
                constexpr ImU32 palette[] = {IM_COL32(44, 102, 99, 255), IM_COL32(96, 77, 127, 255),
                                             IM_COL32(48, 99, 126, 255), IM_COL32(118, 77, 78, 255)};
                return palette[h % std::size(palette)];
            }

            bool Related(ResourceHandle h) const
            {
                const auto selected = layout.selectedResource;
                return selected == h ||
                    (selected != kInvalidHandle && all[h].placement.OverlapsBytes(all[selected].placement));
            }

            void Inspect(ResourceHandle h)
            {
                ResourceTooltip(view, h, cursor);
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                {
                    layout.selectedResource = layout.selectedResource == h ? kInvalidHandle : h;
                    layout.selectedPass = kInvalidHandle;
                }
            }

            void HighlightColumn(ImVec2 pos, float height) const
            {
                const auto column = cursor != kInvalidHandle ? cursor
                    : layout.selectedPass != kInvalidHandle  ? view.passes[layout.selectedPass].ord
                                                             : kInvalidHandle;
                if (column != kInvalidHandle)
                    ImGui::GetWindowDrawList()->AddRectFilled({pos.x + column * step, pos.y},
                                                              {pos.x + (column + 1) * step, pos.y + height},
                                                              IM_COL32(255, 255, 255, 25));
            }

            void Resource(ResourceHandle h)
            {
                auto const& track = layout.tracks[h];
                const bool selected = layout.selectedResource == h;
                const bool related = Related(h);
                auto pos = Row(all[h].name.c_str(), track.sizeLabel.c_str(), row,
                               selected      ? text
                                   : related ? amber
                                             : muted);
                auto* draw = ImGui::GetWindowDrawList();
                const ImVec2 end{pos.x + step * layout.order.size(), pos.y + row};
                if (!ImGui::IsRectVisible(pos, end))
                    return;
                const ImVec2 a{pos.x + step * track.begin, pos.y + 1}, b{pos.x + step * track.end, end.y - 1};
                const bool hovered = labelHovered || (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(a, b));
                draw->AddRectFilled(a, b, Color(h));
                // The darker extension of Current / Previous reserves bytes across the frame boundary.
                const float first = pos.x + step * track.uses.front().ord;
                const float last = pos.x + step * (track.uses.back().ord + 1);
                if (first > a.x)
                    draw->AddRectFilled(a, {first, b.y}, IM_COL32(0, 0, 0, 95));
                if (last < b.x)
                    draw->AddRectFilled({last, a.y}, b, IM_COL32(0, 0, 0, 95));
                for (auto const& use : track.uses)
                {
                    float x = pos.x + (use.ord + .5f) * step, half = std::min(step * .32f, UI::Pixels(2));
                    draw->AddRectFilled({x - half, a.y + 2}, {x + half, b.y - 2},
                                        use.access & writeMask ? amber : teal);
                    if ((use.access & writeMask) && (use.access & ~writeMask))
                        draw->AddRectFilled({x - half, a.y + 2}, {x + half, (a.y + b.y) * .5f}, teal);
                }
                HighlightColumn(pos, row);
                if (related || hovered)
                    draw->AddRect(a, b, selected || hovered ? text : amber);
                if (hovered)
                    Inspect(h);
            }

            void Block(ResourceHandle owner)
            {
                auto const& track = layout.tracks[owner];
                const float height = row * 3;
                const auto label = Format("Allocation #{}", owner);
                auto pos = Row(label.c_str(), track.sizeLabel.c_str(), height, text, owner);
                auto* draw = ImGui::GetWindowDrawList();
                if (ImGui::IsRectVisible({step * layout.order.size(), height}))
                {
                    const double scale = (height - 2) / double(all[owner].placement.bytes);
                    draw->AddRectFilled(pos, {pos.x + step * layout.order.size(), pos.y + height},
                                        ImGui::GetColorU32(ImGuiCol_ChildBg));
                    for (auto h : track.occupants)
                    {
                        auto const& entry = layout.tracks[h];
                        auto const& range = all[h].placement;
                        const ImVec2 a{pos.x + step * entry.begin, pos.y + 1 + float(scale * range.offset)};
                        const ImVec2 b{pos.x + step * entry.end, a.y + float(scale * range.bytes)};
                        const bool hovered = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(a, b);
                        draw->AddRectFilled(a, b, Color(h));
                        if (b.y - a.y >= row && ImGui::CalcTextSize(all[h].name.c_str()).x + UI::Pixels(6) <= b.x - a.x)
                            Label({a.x, (a.y + b.y - row) * .5f}, b.x - a.x, all[h].name.c_str(), text);
                        if (b.y - a.y >= 2)
                            draw->AddRect(a, b,
                                          hovered || layout.selectedResource == h ? text
                                              : Related(h) ? amber
                                                           : ImGui::GetColorU32(ImGuiCol_ChildBg));
                        if (hovered)
                            Inspect(h);
                    }
                    HighlightColumn(pos, height);
                }
                for (auto h : track.occupants)
                    Resource(h);
            }

            void Draw(bool aliases)
            {
                const float width = std::max(1.f, ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ScrollbarSize);
                const float left = std::min(width * .36f, UI::Pixels(275));
                const float inner = left + (width - left) * view.profileZoom;
                const auto flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY |
                    ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_BordersInnerV;
                ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2{});
                if (ImGui::BeginTable(aliases ? "Allocations" : "Lifetimes", 2, flags,
                                      {0, std::max(row * 5, ImGui::GetContentRegionAvail().y)}, inner))
                {
                    ImGui::TableSetupColumn("Resource", ImGuiTableColumnFlags_WidthFixed, left);
                    ImGui::TableSetupColumn("Pass order", ImGuiTableColumnFlags_WidthFixed,
                                            std::max(1.f, inner - left - 2));
                    ImGui::TableSetupScrollFreeze(1, 1);
                    Header();
                    auto matches = [&](ResourceHandle h)
                    {
                        if (!view.resourceFilter.PassFilter(all[h].name.c_str()))
                            return false;
                        return layout.selectedPass == kInvalidHandle ||
                            Ranges::any_of(layout.tracks[h].uses, [&](auto const& use)
                                           { return layout.order[use.ord] == layout.selectedPass; });
                    };
                    bool any = false;
                    auto rows = [&](auto const& resources, const char* heading = nullptr)
                    {
                        for (auto h : resources)
                        {
                            if (!matches(h))
                                continue;
                            if (heading)
                            {
                                ImGui::TableNextRow(ImGuiTableRowFlags_Headers, row);
                                ImGui::TableNextColumn();
                                Label(ImGui::GetCursorScreenPos(), ImGui::GetContentRegionAvail().x, heading, text);
                                heading = nullptr;
                            }
                            Resource(h);
                            any = true;
                        }
                    };
                    if (!aliases)
                        rows(layout.resources);
                    else
                    {
                        for (auto owner : layout.sharedBlocks)
                        {
                            // Filtering an allocation keeps the other occupants for context.
                            if (!Ranges::any_of(layout.tracks[owner].occupants, matches))
                                continue;
                            if (any)
                            {
                                ImGui::TableNextRow(ImGuiTableRowFlags_None, UI::Pixels(2));
                                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, amber);
                            }
                            Block(owner);
                            any = true;
                        }
                        if (!view.profileSharedOnly)
                        {
                            rows(layout.unshared, "Unshared allocations");
                            rows(layout.external, "External resources");
                        }
                    }
                    if (!any)
                    {
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        const bool noShared = aliases && view.profileSharedOnly && layout.sharedBlocks.empty();
                        ImGui::TextDisabled("%s", noShared ? "No shared allocations" : "No matching resources");
                    }
                    ImGui::EndTable();
                }
                ImGui::PopStyleVar();
            }
        };
    } // namespace

    void CameraView::DrawProfiler()
    {
        using enum ProfileMode;
        const float width = ImGui::GetContentRegionAvail().x;
        if (UI::ToolbarTab("Lifetimes", profileMode == Lifetimes))
            profileMode = Lifetimes;
        ImGui::SameLine();
        if (UI::ToolbarTab("Aliasing", profileMode == Aliasing))
            profileMode = Aliasing;
        ImGui::SameLine();
        if (UI::ToolbarTab("GPU time", profileMode == Timing))
            profileMode = Timing;
        if (width > UI::Pixels(profileMode == Timing ? 868 : 610))
            ImGui::SameLine();
        if (ImGui::Button(profilePaused ? "Resume" : "Pause"))
            profilePaused = !profilePaused;
        ImGui::SameLine();
        if (ImGui::Button("Clear history"))
            historyCount = historyIndex = 0;
        if (profileMode == Timing)
        {
            if (width > UI::Pixels(240))
                ImGui::SameLine();
            ImGui::BeginDisabled(!graph || frameGPU <= 0 || TimedPasses(*this).empty());
            if (ImGui::Button("Copy Timing"))
                ImGui::SetClipboardText(TimingCSV(*this).c_str());
            ImGui::SetItemTooltip("Copy the displayed frame's pass timings as CSV");
            ImGui::EndDisabled();
            if (width > UI::Pixels(425))
                ImGui::SameLine();
            ImGui::BeginDisabled(!profileSingleQueue && (!graph || !graph->IsAsyncComputeEnabled()));
            if (ImGui::Checkbox("Single queue", &profileSingleQueue))
            {
                profilePaused = false;
                rebuild = true;
            }
            ImGui::SetItemTooltip("Disable async compute for this view only. Switching rebuilds the graph and resets history.");
            ImGui::EndDisabled();
        }
        if (width > UI::Pixels(profileMode == Timing ? 645 : 420))
            ImGui::SameLine();
        if (frameGPU > 0)
            ImGui::Text("CPU frame %.2f ms    Camera GPU %.2f ms", frameCPU, frameGPU);
        else
            ImGui::TextDisabled("No GPU timestamps");

        if (!graph || profileLayout.order.empty())
        {
            ImGui::TextDisabled("No active passes.");
            return;
        }
        if (profileMode == Timing)
        {
            if (frameGPU > 0)
                DrawTimings(*this);
            return;
        }

        auto const& stats = graph->GetTransientMemoryStats();
        if (width > UI::Pixels(1080))
            ImGui::SameLine();
        ImGui::TextDisabled("%zu passes    %zu resources    %zu aliases", profileLayout.order.size(),
                            profileLayout.resources.size(), stats.sharedObjects);
        if (width > UI::Pixels(440))
            ImGui::SameLine();
        constexpr double mib = 1024. * 1024.;
        ImGui::TextDisabled("%.1f MiB allocated    %.1f MiB saved", stats.allocatedBytes / mib,
                            (double(stats.logicalBytes) - stats.allocatedBytes) / mib);
        ImGui::SetNextItemWidth(std::min(UI::Pixels(220), width * .35f));
        if (ImGui::InputTextWithHint("##Filter", "Filter resources", resourceFilter.InputBuf,
                                     sizeof(resourceFilter.InputBuf)))
            resourceFilter.Build();
        ImGui::SameLine();
        ImGui::SetNextItemWidth(UI::Pixels(95));
        ImGui::SliderFloat("##Zoom", &profileZoom, 1.f, 12.f, "%.1fx", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SameLine();
        if (ImGui::Button("Fit"))
            profileZoom = 1;
        if (width > UI::Pixels(350))
            ImGui::SameLine();
        ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_PlotLines), "Read");
        ImGui::SameLine();
        ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram), "Write");
        if (profileMode == Aliasing)
        {
            if (width > UI::Pixels(480))
                ImGui::SameLine();
            ImGui::Checkbox("Shared only", &profileSharedOnly);
        }
        auto& layout = profileLayout;
        if (layout.selectedPass != kInvalidHandle || layout.selectedResource != kInvalidHandle)
        {
            if (width > UI::Pixels(profileMode == Aliasing ? 620 : 520))
                ImGui::SameLine();
            if (ImGui::Button("Clear selection"))
            {
                layout.selectedPass = kInvalidHandle;
                layout.selectedResource = kInvalidHandle;
            }
            else
            {
                ImGui::SameLine();
                ImGui::TextUnformatted(layout.selectedResource != kInvalidHandle
                                           ? graph->GetTrackedResources()[layout.selectedResource].name.c_str()
                                           : passes[layout.selectedPass].name.data());
            }
        }
        else if (width > UI::Pixels(780))
        {
            ImGui::SameLine();
            ImGui::TextDisabled("%s",
                                profileMode == Aliasing && !layout.sharedBlocks.empty()
                                    ? "Shared maps show pass order across and byte offsets down."
                                    : "Click a pass to filter or a resource to highlight its uses.");
        }
        Timeline{*this}.Draw(profileMode == Aliasing);
    }
} // namespace Editor
