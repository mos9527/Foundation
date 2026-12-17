#include "Progress.hpp"
#include <Renderer/Rasterizer/ProbeBake.hpp>
#include <Renderer/Rasterizer/LightmapBake.hpp>
#include <algorithm>
#include <cmath>
#include <imgui_internal.h>

namespace Editor::UI
{
    using Foundation::Core::Format;
    using Foundation::Core::String;

    Progress Progress::Measure(double elapsed, double work, double total, double seconds)
    {
        double fraction = total > 0 ? work / total : -1;
        if (seconds > 0)
            fraction = std::max(fraction, elapsed / seconds);
        return {elapsed, std::min(fraction, 1.)};
    }

    double Progress::Remaining() const
    {
        if (finished)
            return 0;
        double measured = elapsed - setupSeconds;
        return fraction > 0 && measured > 0 ? measured * (1 - fraction) / fraction : -1;
    }

    int Progress::Percent() const { return finished ? 100 : std::clamp(int(fraction * 100), 0, 99); }

    void Progress::SetProbeStats(const FProbeDebug& debug)
    {
        const auto& c = debug.convergence;
        percentile = c.requiredPercent;
        converged = c.converged;
        probeCount = c.total;
        cacheRSE = percentile ? c.percentileRSE : debug.cacheRSE;
        targetCacheRSE = debug.targetCacheRSE;
        absoluteTrainingTolerance = debug.absoluteTrainingTolerance;
        paths = debug.tracedPaths;
        targetGatherRSE = debug.targetGatherRSE;
        gatherConverged = debug.gatherConverged;
        gatherTotal = debug.gatherTotal;
        gatherLimited = debug.gatherLimited;
        convergedPerTile = debug.convergedPerTile;
        probesPerTile = c.ProbesPerTile(probeCount);
    }

    static String Duration(double seconds)
    {
        if (seconds < 0 || !std::isfinite(seconds))
            return "--:--";
        auto s = static_cast<long long>(seconds);
        if (s >= 3600)
            return Format("{}:{:02}:{:02}", s / 3600, s / 60 % 60, s % 60);
        return Format("{:02}:{:02}", s / 60, s % 60);
    }

    String Progress::Caption() const
    {
        if (finished)
        {
            auto label = elapsed < 60 ? Format("Time: {:.2f} s", elapsed) : Format("Time: {}", Duration(elapsed));
            if (paths)
                label += Format("    {} paths", paths);
            return label;
        }
        auto label = Format("{}Elapsed {}", paused ? "Paused    " : "", Duration(elapsed));
        if (fraction >= 0)
            label += Format("    Remain {}    {}%", Duration(std::ceil(Remaining())), Percent());
        if (percentile && probeCount)
        {
            label += Format("    {}/{} converged    P{} RSE ", converged, probeCount, percentile);
            label += cacheRSE >= 0 ? Format("{:.1f}%", 100 * cacheRSE) : String("--");
        }
        else if (cacheRSE >= 0)
            label += Format("    Cache RSE {:.1f}%", 100 * cacheRSE);
        if (fraction < 0 && targetCacheRSE > 0)
            label += Format("    Target {:.1f}%", 100 * targetCacheRSE);
        if (paths)
            label += Format("    {} paths", paths);
        return label;
    }

    static String CompactPaths(uint64_t paths)
    {
        if (paths >= 1000000000)
            return Format("{:.2f}B paths", paths / 1e9);
        if (paths >= 1000000)
            return Format("{:.2f}M paths", paths / 1e6);
        if (paths >= 10000)
            return Format("{:.1f}k paths", paths / 1e3);
        return Format("{} paths", paths);
    }

    static void DrawProbeGrid(const Progress& p)
    {
        ImGui::Separator();
        if (p.convergedPerTile.empty())
        {
            ImGui::TextUnformatted(p.finished || p.fraction >= 0 ? "No probes mapped to the cache." :
                                                                  "Waiting for the first probe estimates.");
            return;
        }

        ImGui::Text("%u of %u mapped probes converged (%.2f%%)", p.converged, p.probeCount,
                    100.0 * p.converged / p.probeCount);
        ImGui::TextDisabled("Training target %.1f%% RSE for %u%% of mapped probes. Absolute tolerance %.3g",
                            100 * p.targetCacheRSE, p.percentile, p.absoluteTrainingTolerance);

        constexpr ImU32 converged = IM_COL32(142, 173, 83, 255);
        constexpr ImU32 mixed = IM_COL32(227, 169, 76, 255);
        constexpr ImU32 pending = IM_COL32(78, 83, 89, 255);
        const float em = ImGui::GetFontSize();
        const float side = std::max(5.f, std::floor(.55f * em));
        const float pitch = side + std::max(1.f, std::floor(.1f * em));
        const int columns = std::clamp(int((ImGui::GetWindowViewport()->WorkSize.x - 3 * em) / pitch), 1, 64);
        const int tiles = int(p.convergedPerTile.size());
        auto* draw = ImGui::GetWindowDrawList();
        auto origin = ImGui::GetCursorScreenPos();
        ImGui::Dummy({std::min(tiles, columns) * pitch, ((tiles + columns - 1) / columns) * pitch});
        for (int i = 0; i < tiles; ++i)
        {
            auto n = std::min(p.probesPerTile, p.probeCount - uint32_t(i) * p.probesPerTile);
            auto done = p.convergedPerTile[i];
            ImVec2 pos{origin.x + (i % columns) * pitch, origin.y + (i / columns) * pitch};
            draw->AddRectFilled(pos, {pos.x + side, pos.y + side}, done == n ? converged : done ? mixed : pending);
        }
        auto legend = [&](ImU32 color, const char* label)
        {
            auto pos = ImGui::GetCursorScreenPos();
            auto top = pos.y + (ImGui::GetTextLineHeight() - side) * .5f;
            draw->AddRectFilled({pos.x, top}, {pos.x + side, top + side}, color);
            ImGui::Dummy({side, side});
            ImGui::SameLine(0, .3f * em);
            ImGui::TextUnformatted(label);
        };
        legend(converged, "Converged");
        if (p.probesPerTile > 1)
        {
            ImGui::SameLine();
            legend(mixed, "Partial");
        }
        ImGui::SameLine();
        legend(pending, "Unconverged");
        if (p.probesPerTile == 1)
            ImGui::TextDisabled("One mapped probe per square");
        else
            ImGui::TextDisabled("Up to %u mapped probes per square, in probe order", p.probesPerTile);
    }

    static void DrawCacheHistogram(const LightmapBakeDebug& d, float width)
    {
        auto& s = d.stats;
        ImGui::Separator();
        ImGui::Text("Cell RSE %.2f%%    %u met    %u above", d.cacheTarget * 100, s.cacheConverged, s.CacheLimited());
        ImGui::SetItemTooltip("Cells still above the target used all 1024 extra paths.\n"
                              "A cell can meet the target on its last block.");
        ImGui::TextDisabled("%u occupied    %u black    %u refined", s.occupiedCells, s.blackCells, s.refinedCells);
        ImGui::SetItemTooltip("Black cells stop at 256 or more samples. Their relative error is undefined.");
        const float height = 3.5f * ImGui::GetFontSize();
        auto origin = ImGui::GetCursorScreenPos();
        ImGui::Dummy({width, height});
        auto* draw = ImGui::GetWindowDrawList();
        auto peak = *std::max_element(d.extraBlocks.begin(), d.extraBlocks.end());
        float pitch = width / float(d.extraBlocks.size());
        for (size_t i = 0; i < d.extraBlocks.size(); ++i)
        {
            float x = origin.x + i * pitch;
            float bar = height * d.extraBlocks[i] / std::max(peak, 1u);
            auto color = i == d.RefinementBlocks ? IM_COL32(237, 160, 73, 255) : IM_COL32(81, 181, 170, 255);
            if (bar > 0)
                draw->AddRectFilled({x, origin.y + height - std::max(1.f, bar)}, {x + pitch - 1, origin.y + height},
                                    color);
        }
        if (ImGui::IsItemHovered())
        {
            int bin = std::clamp(int((ImGui::GetMousePos().x - origin.x) / pitch), 0, int(d.RefinementBlocks));
            ImGui::SetTooltip("%d extra paths per cell\n%u cells (%.1f%% of occupied)", bin * 64, d.extraBlocks[bin],
                              100. * d.extraBlocks[bin] / std::max(1u, s.occupiedCells));
        }
        ImGui::TextDisabled("0 to 1024 extra paths per cell    %u at max", d.extraBlocks.back());
        ImGui::SetItemTooltip("%llu extra paths across %u cells", (unsigned long long)s.refinementPaths,
                              s.refinedCells);
    }

    static void DrawReceiverGrid(const LightmapBakeDebug& d, float width)
    {
        const bool train = d.phase == d.Train;
        const bool adaptive = !train && d.stats.adaptive;
        constexpr ImU32 pending = IM_COL32(71, 78, 88, 255), partial = IM_COL32(89, 155, 228, 255);
        constexpr ImU32 done = IM_COL32(81, 181, 170, 255), capped = IM_COL32(237, 160, 73, 255);
        const float em = ImGui::GetFontSize();
        const float pitch = std::max(1.f, std::floor(std::min(.49f * width, 13 * em) / d.Side));
        const float size = pitch * d.Side;
        auto* draw = ImGui::GetWindowDrawList();
        auto origin = ImGui::GetCursorScreenPos();
        ImGui::Dummy({size, size});
        draw->AddRectFilled(origin, {origin.x + size, origin.y + size}, IM_COL32(16, 19, 23, 255));
        for (uint32_t i = 0; i < d.tiles.size(); ++i)
        {
            auto& t = d.tiles[i];
            if (!t.covered)
                continue;
            auto n = train ? t.trained : t.gathered;
            float x = origin.x + pitch * (i % d.Side), y = origin.y + pitch * (i / d.Side);
            float side = pitch >= 4 ? pitch - 1 : pitch;
            // Multiple charts can share one tile. Show its completed portion
            // even while the last chart is still waiting for a later batch.
            float fill = std::round(side * n / t.covered);
            if (n && n < t.covered && side >= 2)
                fill = std::clamp(fill, 1.f, side - 1);
            if (fill < side)
                draw->AddRectFilled({x, y}, {x + side, y + side - fill}, n ? partial : pending);
            if (fill > 0)
            {
                auto ink = done;
                if (adaptive)
                    ink = ImGui::GetColorU32(ImLerp(ImGui::ColorConvertU32ToFloat4(capped),
                                                    ImGui::ColorConvertU32ToFloat4(done), float(t.converged) / n));
                draw->AddRectFilled({x, y + side - fill}, {x + side, y + side}, ink);
            }
        }
        if (ImGui::IsItemHovered())
        {
            auto mouse = ImGui::GetMousePos();
            auto x = std::clamp(int((mouse.x - origin.x) / pitch), 0, int(d.Side) - 1);
            auto y = std::clamp(int((mouse.y - origin.y) / pitch), 0, int(d.Side) - 1);
            auto& t = d.tiles[y * d.Side + x];
            ImGui::BeginTooltip();
            ImGui::Text("Atlas tile (%d, %d)    %u covered", x, y, t.covered);
            if (train)
                ImGui::Text("%u trained", t.trained);
            else if (t.gathered)
            {
                ImGui::Text("%u gathered    %.1f spp", t.gathered, double(t.paths) / t.gathered);
                if (adaptive)
                    ImGui::Text("%u met target    %u capped", t.converged, t.gathered - t.converged);
                if (d.stats.trainingPaths)
                    ImGui::Text("%.1f%% cache reuse", 100. * t.reused / t.paths);
            }
            ImGui::EndTooltip();
        }
        ImGui::SameLine();
        ImGui::BeginGroup();
        ImGui::Text("%u / %u", d.completed, d.total);
        ImGui::TextDisabled("%s texels", train ? "Trained" : "Gathered");
        if (d.active)
        {
            ImGui::Text("%u active", d.active);
            if (d.spp)
                ImGui::TextDisabled("Batch %u spp", d.spp);
        }
        else if (d.completed)
            ImGui::Text("%.1f spp", double(d.stats.gatherPaths) / d.completed);
        if (adaptive)
        {
            ImGui::TextDisabled("Texel RSE %.2f%%", 100 * d.gatherTarget);
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(done), "%u met target", d.stats.converged);
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(capped), "%u capped", d.completed - d.stats.converged);
        }
        else
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(done), "Full tile");
        if (d.phase != d.Finished)
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(partial), "Partial tile");
        if (!train && d.stats.trainingPaths && d.stats.gatherPaths)
            ImGui::Text("%.1f%% reuse", 100. * d.stats.reusedPaths / d.stats.gatherPaths);
        ImGui::EndGroup();
    }

    void DrawLightmapProgress(const LightmapBakeDebug& d, float width, bool details)
    {
        if (d.phase == d.Preparing)
            return;
        ImGui::BeginGroup();
        if (d.phase == d.Train || d.stats.trainingPaths)
        {
            ImGui::Text("Train %.2fs", d.trainSeconds);
            ImGui::SameLine();
            if (d.cacheTarget)
            {
                ImGui::Text("Refine %.2fs", d.refineSeconds);
                ImGui::SameLine();
            }
        }
        ImGui::Text("Gather %.2fs", d.gatherSeconds);
        ImGui::EndGroup();
        ImGui::SetItemTooltip("Completed batches\nTrain    %llu paths\nRefine   %llu paths\nGather   %llu paths\n"
                              "Wall time includes frame polling and excludes setup, resolve and upload.",
                              (unsigned long long)d.stats.trainingPaths, (unsigned long long)d.stats.refinementPaths,
                              (unsigned long long)d.stats.gatherPaths);
        if (!details)
            return;
        width = std::max(40.f, width);
        if (d.phase != d.Refine)
            DrawReceiverGrid(d, width);
        else
            ImGui::Text("Scanning cache    %u / %u slots", d.completed, d.total);
        if (d.cacheTarget && d.phase != d.Train)
            DrawCacheHistogram(d, width);
    }

    void TimedProgressBar(Progress p, float width, float height, const char* detail)
    {
        auto label = p.Caption();
        if (p.stage)
            detail = p.stage;
        auto full = detail ? Format("{}    {}", detail, label) : label;
        const float inner = width - 2 * ImGui::GetStyle().FramePadding.x;
        if (ImGui::CalcTextSize(full.c_str()).x <= inner)
            label = full;
        else if (ImGui::CalcTextSize(label.c_str()).x > inner)
        {
            if (p.finished && p.paths)
            {
                label = Format("{}  {}", Duration(p.elapsed), CompactPaths(p.paths));
                if (ImGui::CalcTextSize(label.c_str()).x > inner)
                    label = CompactPaths(p.paths);
            }
            else if (p.finished && p.elapsed < 1)
                label = Format("{:.0f}ms", p.elapsed * 1000);
            else if (p.finished || p.fraction < 0)
                label = p.elapsed < 60 ? Format("{:.1f}s", p.elapsed) : Duration(p.elapsed);
            else
            {
                label = Format("Remain {}    {}%", Duration(std::ceil(p.Remaining())), p.Percent());
                if (ImGui::CalcTextSize(label.c_str()).x > inner)
                    label = Format("{}%", p.Percent());
            }
        }

        // Keep the live count visible even when the full caption only fits in the tooltip.
        if (p.stage && p.paths && label != full)
        {
            auto paths = CompactPaths(p.paths);
            auto clock = Duration(p.elapsed);
            auto metric = p.cacheRSE >= 0 ? Format("RSE {:.1f}%", 100 * p.cacheRSE) : String{};
            if (p.percentile && p.probeCount)
            {
                auto error = metric.empty() ? String("RSE --") : metric;
                metric = Format("{}/{}  P{} {}", p.converged, p.probeCount, p.percentile, error);
            }
            else if (p.fraction < 0 && p.targetCacheRSE > 0)
                metric += Format("  Target {:.1f}%", 100 * p.targetCacheRSE);
            auto progress = p.fraction >= 0 ? Format("  {}%", p.Percent()) : String{};
            if (p.fraction >= 0)
                clock += Format("  Remain {}", Duration(std::ceil(p.Remaining())));
            for (auto& candidate : {Format("{}  {}  {}  {}{}", detail, clock, metric, paths, progress),
                                    Format("{}  {}  {}{}", detail, metric, paths, progress),
                                    Format("{}  {}{}", metric, paths, progress),
                                    Format("{}  {}{}", detail, paths, progress), paths})
                if (ImGui::CalcTextSize(candidate.c_str()).x <= inner)
                {
                    label = candidate;
                    break;
                }
        }
        // Open-ended training has no meaningful ETA until the cache is frozen.
        else if (p.stage && p.fraction < 0 && p.targetCacheRSE > 0 && label != full)
        {
            auto metric = p.cacheRSE >= 0 ? Format("RSE {:.1f}% / {:.1f}%", 100 * p.cacheRSE, 100 * p.targetCacheRSE) :
                Format("Target {:.1f}%", 100 * p.targetCacheRSE);
            for (auto& candidate : {Format("{}  {}  {}", detail, Duration(p.elapsed), metric),
                                    Format("{}  {}", detail, metric), metric})
            {
                if (ImGui::CalcTextSize(candidate.c_str()).x <= inner)
                {
                    label = candidate;
                    break;
                }
            }
        }
        // Preserve a job stage on compact bars. The tooltip always has the full caption.
        else if (p.stage && !p.finished && p.fraction >= 0 && label != full)
        {
            auto compact = Format("{}    {}%", detail, p.Percent());
            auto eta = Format("{}    Remain {}    {}%", detail, Duration(std::ceil(p.Remaining())), p.Percent());
            if (ImGui::CalcTextSize(eta.c_str()).x <= inner)
                label = eta;
            else if (ImGui::CalcTextSize(compact.c_str()).x <= inner)
                label = compact;
            if (p.cacheRSE >= 0)
            {
                auto remaining = Duration(std::ceil(p.Remaining()));
                auto metric = Format("RSE {:.1f}%", 100 * p.cacheRSE);
                for (auto& candidate : {Format("{}  Elapsed {}  Remain {}  {}  {}%", detail, Duration(p.elapsed),
                                               remaining, metric, p.Percent()),
                                        Format("{}  Remain {}  {}  {}%", detail, remaining, metric, p.Percent()),
                                        Format("{}  {}  {}%", detail, metric, p.Percent())})
                {
                    if (ImGui::CalcTextSize(candidate.c_str()).x <= inner)
                    {
                        label = candidate;
                        break;
                    }
                }
            }
        }

        // Center the caption independently of the fill edge, including in a one-line footer.
        float fill = p.finished ? 1.f : float(p.fraction);
        if (fill < 0)
            fill = p.paused ? 0.f : -float(ImGui::GetTime());
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImGui::GetColorU32(ImGuiCol_CheckMark, .35f));
        ImGui::ProgressBar(fill, {width, height}, "");
        ImGui::PopStyleColor();
        const auto pos = ImGui::GetItemRectMin();
        const auto size = ImGui::CalcTextSize(label.c_str());
        if (size.x <= width)
            ImGui::GetWindowDrawList()->AddText({pos.x + (width - size.x) * .5f, pos.y + (height - size.y) * .5f},
                                                ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
        if (ImGui::BeginItemTooltip())
        {
            const float em = ImGui::GetFontSize();
            float wrap = std::max(1.f, ImGui::GetWindowViewport()->WorkSize.x - 3 * em);
            if (p.percentile)
                wrap = std::min(wrap, 44 * em);
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
            ImGui::TextUnformatted(full.c_str());
            ImGui::PopTextWrapPos();
            if (p.targetGatherRSE > 0 && p.gatherTotal)
                ImGui::Text("Gather RSE %.2f%%    %u / %u probes met target, %u at path limit",
                            100 * p.targetGatherRSE, p.gatherConverged, p.gatherTotal, p.gatherLimited);
            if (p.percentile)
                DrawProbeGrid(p);
            if (p.lightmap && p.lightmap->phase != LightmapBakeDebug::Preparing)
            {
                ImGui::Separator();
                DrawLightmapProgress(*p.lightmap, std::min(wrap, 22 * em));
            }
            ImGui::EndTooltip();
        }
    }
} // namespace Editor::UI
