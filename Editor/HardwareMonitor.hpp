#pragma once
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <string_view>

namespace Editor
{
    struct VideoMemory
    {
        uint64_t used{}, budget{};
        uint64_t Available() const { return budget > used ? budget - used : 0; }
        uint64_t OverBudget() const { return used > budget ? used - budget : 0; }
    };

    struct Sensors
    {
        std::optional<float> gpuLoad, gpuClock, gpuWatts, gpuMemoryMB, cpuLoad, cpuClock;
    };

    // MSI Afterburner hardware monitoring protocol, version 2. The producer owns all strides.
    // Read only the numeric fields we use. Its strings can be localized and need not terminate.
    inline Sensors ReadHardwareMonitor(std::span<const uint8_t> bytes, std::string_view gpuPrefix, int64_t now)
    {
        auto word = [&](size_t offset)
        {
            uint32_t value;
            std::memcpy(&value, bytes.data() + offset, sizeof(value));
            return value;
        };
        if (bytes.size() < 32 || word(0) != 0x4d41484d || word(4) >> 16 != 2)
            return {};
        const size_t start = word(8), count = word(12), stride = word(16);
        const int64_t age = now - word(20);
        const size_t adapters = word(24), adapterStride = word(28);
        if (age < -1 || age > 10 || start < 32 || start > bytes.size() || stride < 1324 ||
            count > 16384 || count > (bytes.size() - start) / stride)
            return {};
        const size_t table = start + count * stride;
        if (adapters > 256 || adapterStride < 260 || adapters > (bytes.size() - table) / adapterStride)
            return {};

        // The monitor and Vulkan may enumerate adapters in different orders. Skip ambiguous matches.
        std::optional<uint32_t> gpu;
        for (uint32_t i = 0; i < adapters && !gpuPrefix.empty(); ++i)
        {
            const auto* id = reinterpret_cast<const char*>(bytes.data() + table + i * adapterStride);
            if (!std::string_view(id, 260).starts_with(gpuPrefix))
                continue;
            if (gpu)
            {
                gpu.reset();
                break;
            }
            gpu = i;
        }

        Sensors result;
        for (size_t i = 0; i < count; ++i)
        {
            const size_t row = start + i * stride;
            const float value = std::bit_cast<float>(word(row + 1300));
            if (!std::isfinite(value) || value < 0 || value == std::numeric_limits<float>::max())
                continue;
            const auto index = word(row + 1316), source = word(row + 1320);
            if (index == UINT32_MAX) // Aggregate CPU, excluding individual logical cores.
            {
                if (source == 0x90) result.cpuLoad = value;
                if (source == 0xa0) result.cpuClock = value;
            }
            else if (gpu == index)
            {
                switch (source)
                {
                case 0x20: result.gpuClock = value; break;
                case 0x30: result.gpuLoad = value; break;
                case 0x31: result.gpuMemoryMB = value; break;
                case 0x61: result.gpuWatts = value; break;
                }
            }
        }
        return result;
    }
}
