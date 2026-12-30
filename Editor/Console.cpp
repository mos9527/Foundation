#include "Console.hpp"
#include "Style.hpp"
#include <SDL3/SDL.h>
#include <filesystem>
#ifdef _WIN32
#include <share.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace Editor
{
    static std::FILE* OpenEditorLog(const std::filesystem::path& path)
    {
        // Only truncate once we own the log. A concurrent batch cook still logs to stderr.
#ifdef _WIN32
        return _wfsopen(path.c_str(), L"wb", _SH_DENYWR);
#else
        int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0666);
        if (fd < 0) return nullptr;
        if (flock(fd, LOCK_EX | LOCK_NB) != 0 || ftruncate(fd, 0) != 0)
        {
            close(fd);
            return nullptr;
        }
        auto* file = fdopen(fd, "wb");
        if (!file) close(fd);
        return file;
#endif
    }

    ConsoleLog::ConsoleLog()
    {
        const char* base = SDL_GetBasePath();
        if (base)
            file = OpenEditorLog(std::filesystem::u8path(base) / "Editor.log");
        Foundation_SetLogSink(
            [](void* context, LogLevel level, const char* tag, double time, const char* message)
            {
                auto& log = *static_cast<ConsoleLog*>(context);
                auto text = Foundation::Core::Format("{:.3f}  [{}]  {}  {}", time, format_as<false>(level), tag, message);
                if (log.file)
                {
                    text.push_back('\n');
                    const bool written = std::fwrite(text.data(), 1, text.size(), log.file) == text.size();
                    if (!written || std::fflush(log.file) != 0)
                    {
                        std::fclose(log.file);
                        log.file = nullptr;
                        std::fputs("Could not write to Editor.log.\n", stderr);
                    }
                    text.pop_back();
                }
                std::lock_guard lock(log.mutex);
                if (log.pending.size() >= capacity)
                    log.pending.pop_front();
                log.pending.push_back({log.nextSequence++, level, std::move(text)});
            },
            this);
        if (!file)
            LOG(Editor, LogWarn, "Could not open Editor.log in the executable directory.");
#ifdef _WIN32
        const auto pid = GetCurrentProcessId();
#else
        const auto pid = getpid();
#endif
        SDL_Time now;
        SDL_DateTime utc;
        if (SDL_GetCurrentTime(&now) && SDL_TimeToDateTime(now, &utc, false))
            LOG(Editor, LogInfo, "Session started {:04}-{:02}-{:02} {:02}:{:02}:{:02} UTC (PID {})",
                utc.year, utc.month, utc.day, utc.hour, utc.minute, utc.second, pid);
    }
    ConsoleLog::~ConsoleLog()
    {
        Foundation_SetLogSink(nullptr, nullptr);
        if (file) std::fclose(file);
    }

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
