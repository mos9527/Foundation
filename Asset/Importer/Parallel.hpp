#pragma once
#include <Core/JobSystem.hpp>
#include <algorithm>
#include <thread>

namespace Asset
{
    inline unsigned ImportConcurrency()
    {
        return std::clamp(std::thread::hardware_concurrency() / 2, 1u, 8u);
    }

    // Import items have uneven costs. Each worker takes the next item when it finishes.
    // Limit concurrency (including the caller) if individual items also launch threads.
    template <class Fn>
    void ForEachImportItem(Foundation::Core::JobSystem* workers, Foundation::Core::StringView name, size_t count,
                           std::atomic_bool const* cancel, Fn&& process, size_t concurrency = SIZE_MAX)
    {
        if (!workers || !workers->GetWorkerCount() || count < 2 || concurrency < 2)
        {
            for (size_t i = 0; i < count && !(cancel && cancel->load()); ++i)
                process(i);
            return;
        }

        std::atomic_size_t next{};
        auto takeItems = [&]
        {
            while (!(cancel && cancel->load()))
            {
                size_t i = next.fetch_add(1, std::memory_order_relaxed);
                if (i >= count)
                    break;
                process(i);
            }
        };
        auto barrier = workers->CreateBarrier();
        size_t helpers = std::min({workers->GetWorkerCount(), count - 1, concurrency - 1});
        for (size_t i = 0; i < helpers; ++i)
            barrier.Add(workers->CreateJob(name, takeItems));
        takeItems();
        workers->Wait(barrier);
    }
} // namespace Asset
