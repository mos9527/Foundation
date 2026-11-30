#pragma once
#include "Logging.hpp"

// Called under the log lock. The sink must copy strings it retains and must not log recursively.
using FoundationLogSink = void (*)(void*, LogLevel, const char*, double, const char*);
void Foundation_SetLogSink(FoundationLogSink sink, void* context);
