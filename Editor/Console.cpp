#include "Console.hpp"
#include "Style.hpp"

namespace Editor
{
    ConsoleLog::ConsoleLog()
    {
        Foundation_SetLogSink(
            [](void* context, LogLevel level, const char* tag, double time, const char* message)
            {
                auto& log = *static_cast<ConsoleLog*>(context);
                std::lock_guard lock(log.mutex);
                if (log.pending.size() >= capacity)
                    log.pending.pop_front();
                log.pending.push_back(
                    {level, fmt::format("{:.3f}  [{}]  {}  {}", time, format_as<false>(level), tag, message)});
            },
            this);
    }
    ConsoleLog::~ConsoleLog() { Foundation_SetLogSink(nullptr, nullptr); }

    void ConsoleLog::Draw()
    {
        static ImGuiTextFilter filter;
        filter.Draw("Filter", UI::Pixels(160));
        ImGui::SameLine();
        bool clear = ImGui::Button("Clear");
        ImGui::SameLine();
        bool copy = ImGui::Button("Copy");
        std::deque<Line> incoming;
        {
            std::lock_guard lock(mutex);
            incoming.swap(pending);
        }
        for (auto& line : incoming)
        {
            if (lines.size() == capacity)
                lines.pop_front();
            lines.push_back(std::move(line));
        }
        if (clear)
            lines.clear();
        if (ImGui::BeginChild("Messages", {}, 0, ImGuiWindowFlags_HorizontalScrollbar))
        {
            bool atEnd = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1;
            if (copy)
                ImGui::LogToClipboard();
            for (auto const& line : lines)
            {
                if (!filter.PassFilter(line.text.c_str()))
                    continue;
                auto color = line.level >= LogWarn ? ImGuiCol_PlotHistogram
                    : line.level == LogDebug       ? ImGuiCol_TextDisabled
                                                   : ImGuiCol_Text;
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(color));
                ImGui::TextUnformatted(line.text.c_str());
                ImGui::PopStyleColor();
            }
            if (copy)
                ImGui::LogFinish();
            if (atEnd)
                ImGui::SetScrollHereY(1);
        }
        ImGui::EndChild();
    }
} // namespace Editor
