#include "HardwareStats.hpp"
#include <RHIVulkan/Device.hpp>
#ifdef _WIN32
#include <Core/MemoryMapped.hpp>
#include <ctime>
#include <dxgi1_4.h>
#include <wrl/client.h>
#endif

namespace Editor
{
    using namespace Foundation::Core;
    using namespace Foundation::RHI;

#ifdef _WIN32
    struct HardwareStats::WindowsAdapter
    {
        Microsoft::WRL::ComPtr<IDXGIAdapter3> dxgi;
        UINT node{};
        String gpuPrefix;

        explicit WindowsAdapter(const VulkanDevice& device)
        {
            const auto& gpu = device.GetVkPhysicalDeviceProperties();
            gpuPrefix = Format("VEN_{:04X}&DEV_{:04X}&", gpu.vendorID, gpu.deviceID);

            // Vulkan and DXGI adapter indices are unrelated. Only query the node backing this device.
            auto properties = device.GetVkPhysicalDevice().getProperties2<vk::PhysicalDeviceProperties2,
                                                                          vk::PhysicalDeviceIDProperties>();
            const auto& id = properties.get<vk::PhysicalDeviceIDProperties>();
            if (!id.deviceLUIDValid || !std::has_single_bit(id.deviceNodeMask))
                return;
            LUID luid;
            static_assert(sizeof(luid) == VK_LUID_SIZE);
            std::memcpy(&luid, id.deviceLUID.data(), sizeof(luid));
            node = std::countr_zero(id.deviceNodeMask);
            Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
            if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
                factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&dxgi));
        }

        std::optional<VideoMemory> Query(DXGI_MEMORY_SEGMENT_GROUP group) const
        {
            DXGI_QUERY_VIDEO_MEMORY_INFO info{};
            if (!dxgi || FAILED(dxgi->QueryVideoMemoryInfo(node, group, &info)) || (!info.Budget && !info.CurrentUsage))
                return {};
            return VideoMemory{info.CurrentUsage, info.Budget};
        }
    };
#endif

    void HardwareStats::Update(const VulkanDevice& device, double now)
    {
        if (now < nextSample)
            return;
        nextSample = now + .5;
        rows.clear();
        rows.push_back({"Adapter", device.GetVkPhysicalDeviceProperties().deviceName.data()});
#ifdef _WIN32
        if (!adapter)
            adapter = ConstructShared<WindowsAdapter>(GLOBAL_ALLOC, device);
        local = adapter->Query(DXGI_MEMORY_SEGMENT_GROUP_LOCAL);
        nonLocal = adapter->Query(DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL);

        // Reopen each sample so we never pin a stale section across Afterburner restarts.
        MemoryMappedFile mapping;
        if (mapping.TryOpenSharedReadOnly(L"MAHMSharedMemory"))
        {
            auto sensors = ReadHardwareMonitor(mapping.Bytes(), adapter->gpuPrefix, std::time(nullptr));
            auto add = [&](const char* label, std::optional<float> value, const char* unit)
            {
                if (value)
                    rows.push_back({label, Format("{:.0f} {}", *value, unit)});
            };
            add("GPU load", sensors.gpuLoad, "%");
            add("GPU clock", sensors.gpuClock, "MHz");
            add("GPU power", sensors.gpuWatts, "W");
            add("GPU memory", sensors.gpuMemoryMB, "MB");
            add("CPU load", sensors.cpuLoad, "%");
            add("CPU clock", sensors.cpuClock, "MHz");
        }
#endif
        constexpr double mib = 1024. * 1024.;
        auto budgetRow = [&](const char* label, const char* overLabel, VideoMemory memory)
        {
            rows.push_back({label, Format("{:.0f} / {:.0f} MiB", memory.used / mib, memory.budget / mib)});
            if (auto excess = memory.OverBudget())
                rows.push_back({overLabel, Format("{:.1f} MiB", excess / mib), Highlight::OverBudget});
        };
        if (local)
            budgetRow("DXGI local", "Local over budget", *local);
        else if (device.GetCapabilities().memoryBudget)
        {
            size_t used, budget;
            device.QueryBudget(RHIDeviceHeapType::Local, used, budget);
            if (budget)
                budgetRow("Vulkan local", "Local over budget", {used, budget});
        }
        if (nonLocal)
            budgetRow("DXGI non-local", "Non-local over budget", *nonLocal);
    }
}
