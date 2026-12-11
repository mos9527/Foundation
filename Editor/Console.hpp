#pragma once
#include <Core/Container.hpp>
#include <Core/LogSink.hpp>
#include <cstdint>
#include <cstdio>
#include <mutex>

struct ImGuiTextFilter;

namespace Editor
{
    class ConsoleLog
    {
        std::FILE* file{};
        struct Line
        {
            uint64_t sequence;
            LogLevel level;
            Foundation::Core::String text;
        };
        std::mutex mutex;
        static constexpr size_t capacity = 2048;
        Foundation::Core::Deque<Line> pending{GLOBAL_ALLOC}, lines{GLOBAL_ALLOC};
        uint64_t nextSequence{};
        void Flush();
        void DrawMessages(uint64_t first, float height, const ImGuiTextFilter* filter, bool copy);

    public:
        ConsoleLog();
        ~ConsoleLog();
        uint64_t NextSequence();
        void DrawSince(uint64_t first, float height);
        void Draw(float footerHeight);
    };
} // namespace Editor
