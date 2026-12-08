#include "Progress.hpp"
#include <algorithm>
#include <cmath>
#include <imgui.h>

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
        return fraction > 0 && elapsed > 0 ? elapsed * (1 - fraction) / fraction : -1;
    }

    int Progress::Percent() const { return finished ? 100 : std::clamp(int(fraction * 100), 0, 99); }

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
            return elapsed < 60 ? Format("Time: {:.2f} s", elapsed) : Format("Time: {}", Duration(elapsed));
        auto label = Format("{}Elapsed {}", paused ? "Paused    " : "", Duration(elapsed));
        if (fraction >= 0)
            label += Format("    Remain {}    {}%", Duration(std::ceil(Remaining())), Percent());
        return label;
    }

    void TimedProgressBar(Progress p, float width, float height, const char* detail)
    {
        auto label = p.Caption();
        auto full = detail ? Format("{}    {}", detail, label) : label;
        const float inner = width - 2 * ImGui::GetStyle().FramePadding.x;
        if (ImGui::CalcTextSize(full.c_str()).x <= inner)
            label = full;
        else if (ImGui::CalcTextSize(label.c_str()).x > inner)
        {
            if (p.finished && p.elapsed < 1)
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
        ImGui::SetItemTooltip("%s", full.c_str());
    }
} // namespace Editor::UI
