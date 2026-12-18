#pragma once
#include <Core/Container.hpp>
#include <SDL3/SDL_timer.h>

struct FProbeDebug;
struct LightmapBakeDebug;

namespace Editor::UI
{
    // One clock per operation. Keep timing independent of which panels are open.
    class ProgressTimer
    {
        double accumulated{}, since{-1};

    public:
        static double Now() { return double(SDL_GetTicksNS()) * 1e-9; }
        void Start(double now = Now())
        {
            accumulated = 0;
            since = now;
        }
        void Resume(double now = Now())
        {
            if (since < 0)
                since = now;
        }
        void Pause(double now = Now())
        {
            accumulated = Elapsed(now);
            since = -1;
        }
        double Elapsed(double now = Now()) const { return accumulated + (since < 0 ? 0 : now - since); }
    };

    struct Progress
    {
        double elapsed;
        double fraction; // Negative for open-ended work.
        bool finished{};
        bool paused{};
        const char* stage{};
        float cacheRSE{-1}, targetCacheRSE{}, absoluteTrainingTolerance{};
        uint64_t paths{};
        uint32_t converged{}, probeCount{}, percentile{};

        float targetGatherRSE{};
        uint32_t gatherConverged{}, gatherTotal{}, gatherLimited{};
        Foundation::Core::Span<const uint32_t> convergedPerTile{};
        uint32_t probesPerTile{};

        const LightmapBakeDebug* lightmap{};
        double setupSeconds{}; // Exclude preparation from the throughput estimate.

        void SetProbeStats(const FProbeDebug& debug);
        // If both limits are set, the first one reached ends the job.
        static Progress Measure(double elapsed, double work, double total, double seconds = 0);
        double Remaining() const;
        int Percent() const;
        Foundation::Core::String Caption() const;
    };

    void DrawLightmapProgress(const LightmapBakeDebug& debug, float width, bool details = true);
    void TimedProgressBar(Progress progress, float width, float height, const char* detail = nullptr);
} // namespace Editor::UI
