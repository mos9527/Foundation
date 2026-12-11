#include "Console.hpp"
#include "Style.hpp"
#include <SDL3/SDL.h>
#include <filesystem>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace Editor
{
    static std::FILE* OpenEditorLog(const std::filesystem::path& path)
    {
#ifdef _WIN32
        // Append at the OS level so a batch cook can write alongside a live Editor.
        auto handle = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return nullptr;
        int fd = _open_osfhandle(reinterpret_cast<intptr_t>(handle), _O_WRONLY | _O_BINARY);
        if (fd < 0)
        {
            CloseHandle(handle);
            return nullptr;
        }
        auto* file = _fdopen(fd, "wb");
        if (!file) _close(fd);
        return file;
#else
        return std::fopen(path.c_str(), "ab");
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
