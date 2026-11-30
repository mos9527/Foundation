#pragma once
#include <Core/LogSink.hpp>
#include <deque>
#include <mutex>
#include <string>

namespace Editor
{
    class ConsoleLog
    {
        struct Line
        {
            LogLevel level;
            std::string text;
        };
        std::mutex mutex;
        static constexpr size_t capacity = 2048;
        std::deque<Line> pending, lines;

    public:
        ConsoleLog();
        ~ConsoleLog();
        void Draw();
    };
} // namespace Editor
