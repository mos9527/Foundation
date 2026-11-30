#include <Platform/Logging.hpp>
#include "LogSink.hpp"

using namespace Foundation;
using namespace Core;

Mutex gLogImplMutex;
static FoundationLogSink logSink{};
static void* logContext{};
void Foundation_SetLogSink(FoundationLogSink sink, void* context)
{
    std::unique_lock lock(gLogImplMutex);
    logSink = sink;
    logContext = context;
}

void Foundation_LogImpl(LogLevel level, const char* tag, const char* formatted)
{
    static auto init = std::chrono::steady_clock::now();
    auto now = std::chrono::steady_clock::now() - init;
    auto seconds = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count() / 1e9;
    std::unique_lock lock(gLogImplMutex);
    Platform::WriteLog(level, tag, seconds, formatted);
    if (logSink)
        logSink(logContext, level, tag, seconds, formatted);
}

void Foundation_PrintImpl(const char* formatted, bool flush)
{
    std::unique_lock lock(gLogImplMutex);
    Platform::Print(formatted, flush);
}
