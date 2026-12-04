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
                    {log.nextSequence++, level, Foundation::Core::Format("{:.3f}  [{}]  {}  {}", time, format_as<false>(level), tag, message)});
            },
            this);
    }
    ConsoleLog::~ConsoleLog() { Foundation_SetLogSink(nullptr, nullptr); }

    uint64_t ConsoleLog::NextSequence()
    {
        std::lock_guard lock(mutex);
        return nextSequence;
    }

    void ConsoleLog::Flush()
    {
        Foundation::Core::Deque<Line> incoming{GLOBAL_ALLOC};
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
    }

    void ConsoleLog::DrawMessages(uint64_t first, float height, const ImGuiTextFilter* filter, bool copy)
    {
        if (ImGui::BeginChild("Messages", {0, height}, 0, ImGuiWindowFlags_HorizontalScrollbar))
        {
            bool atEnd = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1;
            if (copy)
                ImGui::LogToClipboard();
            for (auto const& line : lines)
            {
                if (line.sequence < first || (filter && !filter->PassFilter(line.text.c_str())))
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

    void ConsoleLog::DrawSince(uint64_t first, float height)
    {
        Flush();
        DrawMessages(first, height, nullptr, false);
    }

    void ConsoleLog::Draw(float footerHeight)
    {
        static ImGuiTextFilter filter;
        filter.Draw("Filter", UI::Pixels(160));
        ImGui::SameLine();
        Flush();
        if (ImGui::Button("Clear"))
            lines.clear();
        ImGui::SameLine();
        bool copy = ImGui::Button("Copy");
        DrawMessages(0, -footerHeight, &filter, copy);
    }
} // namespace Editor
