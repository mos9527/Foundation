#include <Core/JobSystem.hpp>
#include <array>
#include <bit>

using namespace Foundation::Core;

namespace
{
    void CheckLargeDispatch(size_t workers, size_t capacity)
    {
        // The Bistro relight has more chunks than the editor has job slots.
        constexpr size_t count = 666666;
        constexpr size_t step = 128;
        std::array<Atomic<unsigned>, (count + step - 1) / step> visits{};
        JobSystem jobs({.workerCount = workers, .maxJobs = capacity, .readyQueueSize = std::bit_ceil(capacity),
                        .allocator = GLOBAL_ALLOC});
        auto barrier = jobs.ParallelFor("Relight probes", count, step, [&](size_t begin, size_t end, JobContext&)
        {
            CHECK(begin < count && begin % step == 0);
            CHECK(end == std::min(begin + step, count));
            visits[begin / step].fetch_add(1, std::memory_order_relaxed);
        });
        if (!workers)
            CHECK(!barrier.IsEmpty());
        jobs.Wait(barrier);
        for (auto const& visit : visits)
            CHECK(visit.load(std::memory_order_relaxed) == 1);
    }
}

int main()
{
    CheckLargeDispatch(8, 4096);
    CheckLargeDispatch(8, 4);
    CheckLargeDispatch(0, 1);
}
