#pragma once
#include <Core/JobSystem.hpp>

namespace Asset
{
    // Import items have uneven costs. Each worker takes the next item when it finishes.
    template <class Fn>
    void ForEachImportItem(Foundation::Core::JobSystem* workers, Foundation::Core::StringView name, size_t count,
                           std::atomic_bool const* cancel, Fn&& process)
    {
        if (!workers || !workers->GetWorkerCount() || count < 2)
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
        size_t helpers = std::min(workers->GetWorkerCount(), count - 1);
        for (size_t i = 0; i < helpers; ++i)
            barrier.Add(workers->CreateJob(name, takeItems));
        takeItems();
        workers->Wait(barrier);
    }
} // namespace Asset
