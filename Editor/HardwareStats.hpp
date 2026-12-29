#pragma once
#include <Core/Container.hpp>
#include "HardwareMonitor.hpp"

namespace Foundation::RHI { class VulkanDevice; }

namespace Editor
{
    struct HardwareStats
    {
        enum class Highlight { Normal, OverBudget, Enabled };
        struct Row
        {
            const char* label;
            Foundation::Core::String value;
            Highlight highlight{};
        };
        Foundation::Core::Vector<Row> rows{GLOBAL_ALLOC};
        std::optional<VideoMemory> local, nonLocal;
        void Update(const Foundation::RHI::VulkanDevice& device, double now);

    private:
        double nextSample{};
#ifdef _WIN32
        struct WindowsAdapter;
        Foundation::Core::SharedPtr<WindowsAdapter> adapter;
#endif
    };
}
