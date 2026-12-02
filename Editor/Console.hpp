#pragma once
#include <Core/LogSink.hpp>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>

struct ImGuiTextFilter;

namespace Editor
{
    class ConsoleLog
    {
        struct Line
        {
            uint64_t sequence;
            LogLevel level;
            std::string text;
        };
        std::mutex mutex;
        static constexpr size_t capacity = 2048;
        std::deque<Line> pending, lines;
        uint64_t nextSequence{};
        void Flush();
        void DrawMessages(uint64_t first, float height, const ImGuiTextFilter* filter, bool copy);

    public:
        ConsoleLog();
        ~ConsoleLog();
        uint64_t NextSequence();
        void DrawSince(uint64_t first, float height);
        void Draw();
    };
} // namespace Editor
