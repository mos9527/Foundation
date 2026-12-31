/**
 * @file
 * @brief Probe baking, sample budgets and convergence diagnostics.
 * For proposals on sharing samples and allocating work, see sections C and E of PATH_GUIDED_BAKE_PLAN.md.
 *
 * @note References:
 *  - Chen et al., Spatial Multiple Importance Sampling for Real-Time Irradiance Probes
 *    - https://doi.org/10.1109/TVCG.2026.3669877
 *  - Grittmann et al., Efficiency-Aware Multiple Importance Sampling
 *    - https://graphics.cg.uni-saarland.de/papers/grittmann-2022-eamis.pdf
 *  - Adaptive Dynamic Global Illumination, on allocating work across probes and directions
 *    - https://sayan1an.github.io/pdfs/adgi.pdf
 */

#pragma once
#include "../Renderer.hpp"

struct FProbeConvergence
{
    uint32_t requiredPercent{}, converged{}, total{};
    float percentileRSE{-1};
    // Consecutive mapped probes share a tile on large bakes.
    static uint32_t ProbesPerTile(uint32_t mapped) { return std::max(1u, (mapped + 1023u) / 1024u); }
    bool Reached() const { return total && requiredPercent && 100ull * converged >= uint64_t(requiredPercent) * total; }
};

// Transient, indexed like FProbeVolume::probes. Negative estimates mean insufficient data.
struct FProbeDebug
{
    struct Probe
    {
        uint32_t samples{};
        float reuse{-1}, gatherError{-1}, cacheError{-1};
    };
    struct Surface
    {
        uint32_t tag{}, samples{};
        float error{-1};
        uint32_t hits{};
    };
    Vector<Probe> probes{GLOBAL_ALLOC};
    Vector<float3> relocations{GLOBAL_ALLOC};
    Vector<Surface> surfaces{GLOBAL_ALLOC};
    Vector<float> probeRSE{GLOBAL_ALLOC}; // Optional pilot estimate, indexed like probes.
    Vector<uint32_t> convergedPerTile{GLOBAL_ALLOC}; // Last complete per-probe checkpoint, for the progress grid.
    uint32_t leafCells{}, disagreeingCells{}, uncoveredCells{};
    uint32_t disputedQuadrants{}, blockedQuadrants{}, faceCornerRays{};
    uint32_t surfaceCells{}, surfacePlanes{}; // Cells surveyed and oriented receiver masks retained.
    uint32_t receiverProbes{}, receiverHits{}; // Supported probes and surface samples in the receiver guide.
    float targetGatherRSE{};
    uint32_t gatherTotal{}, gatherConverged{}, gatherLimited{};
    float invCellSize{};
    FProbeConvergence convergence;
    uint64_t tracedPaths{}; // Lighting pilots, cache training (including refinement), and gather.
    uint64_t trainingPaths{}, refinementPaths{}; // Total training includes refinement.
    float cacheRSE{-1}; // Mean cell RSE weighted by initial hit frequency.
    float targetCacheRSE{}; // Positive only for target-driven training.
    float absoluteTrainingTolerance{}; // Per-probe allowance in diffuse transfer units.
    bool hasUsableEstimate{};
    bool ReachedTarget() const
    {
        if (convergence.requiredPercent)
            return convergence.Reached();
        return targetCacheRSE > 0 && hasUsableEstimate && cacheRSE >= 0 && cacheRSE <= targetCacheRSE;
    }
    const char* TrainingStatus() const
    {
        if (!targetCacheRSE)
            return "";
        if (convergence.requiredPercent)
        {
            if (!convergence.total)
                return "No measured probe contributions";
            return ReachedTarget() ? "Probe target reached" : "Probe target unmet";
        }
        if (cacheRSE < 0)
            return "No measurable cache RSE";
        return ReachedTarget() ? "Cache target reached" : "Cell limit reached";
    }
};
static_assert(sizeof(FProbeDebug::Probe) == 16 && sizeof(FProbeDebug::Surface) == 16);

// First-direction proposal for PRT gather. Standalone fields store only the result.
enum class ProbeGuide { Uniform, Transport, Relit, Receiver };

// Authoring boxes in world space. Counts are ignored. Levels 0, 1 and 2
// request base, 3x and 9x spacing on the same scene lattice.
struct ProbePlacement
{
    FProbeGrid box;
    int minLevel{}, maxLevel{2};
    bool operator==(ProbePlacement const&) const = default;
};

struct ProbeBakeSettings
{
    FProbeGrid grid{};
    // Read synchronously in Begin. Empty selects the entire supplied grid.
    Span<const ProbePlacement> regions{};
    uint32_t samples{4096};
    float targetGatherRSE{}; // Positive enables per-probe stopping, with samples as the minimum.
    uint32_t maxGatherSamples{65536};
    static constexpr ProbeGuide DefaultGuide = ProbeGuide::Receiver;
    ProbeGuide guide{DefaultGuide}; // Static bakes always use uniform directions.
    uint32_t trainingSamples{}; // Extra paths per valid probe. Zero selects the automatic budget.
    static constexpr uint32_t AutoTrainingSamples(uint32_t gather) { return (gather + 1) / 2; }
    bool adaptiveTraining{true}, stopAtCacheRSE{true};
    uint32_t requiredConvergence{99}; // Zero uses the global mean. Otherwise require this percentage of probes.
    static constexpr uint32_t DefaultInitialTrainingSamples = 1024;
    uint32_t initialTrainingSamples{DefaultInitialTrainingSamples}, maxCellSamples{}; // Zero leaves refinement uncapped.
    float targetCacheRSE{.1f};
    static constexpr float DefaultAbsoluteTrainingTolerance = 5e-5f;
    float absoluteTrainingTolerance{DefaultAbsoluteTrainingTolerance}; // Zero uses relative error alone.
    uint32_t bounces{4};
    uint32_t seed{};
    uint32_t batchSize{64}; // Paths per workgroup. Several dispatches can share one submission.
    // One entry per committed instance. Empty selects static mesh geometry.
    Span<const uint32_t> contributors{};
    bool visibility{}, adaptive{}, adaptiveSampling{};
    bool precomputeRadianceTransfer{
        true}; // Sky relighting and directional sky visibility. Disable for fixed diffuse SH.
    bool surfaceCache{true}; // Bake-only, biased reuse of indirect diffuse transfer at the first surface.
    LightSampler lightSamplerMode{LightSampler::BVH};
    uint32_t subdivisionLevels{1}; // Adaptive layouts support one or two 3x steps.
    bool collectDebug{}, retainSurfaces{};
    float sunHalfArc{}; // Degrees either side of the selected sun. Zero keeps the bounce fixed.

    [[nodiscard]] FProbeStorage BaseStorage(uint64_t probes, uint64_t cells) const
    {
        return {.probes = probes, .baseCells = cells, .classified = visibility || adaptive, .octants = adaptive,
                .transfer = precomputeRadianceTransfer, .sun = sunHalfArc > 0};
    }
};

// Count the same covered cells and base vertices as Begin, without tracing.
struct ProbeBaseStats
{
    uint32_t probes{}, cells{}, tiles{};
};
[[nodiscard]] ProbeBaseStats ProbeBaseLayout(ProbeBakeSettings const& input);

// Advance on the render thread between scene commits. Keep the scene, pipeline cache
// and job system alive through Finish or Cancel. Async callers poll once per frame.
// Cancel drains only outstanding bake work before releasing the borrowed resources.
class ProbeBake
{
public:
    enum class Execution { Blocking, Async };
    explicit ProbeBake(Execution execution = Execution::Blocking);
    ~ProbeBake();
    ProbeBake(ProbeBake const&) = delete;
    ProbeBake& operator=(ProbeBake const&) = delete;
    bool Begin(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs, GPUScene& scene,
               ProbeBakeSettings const& settings, String& error);
    bool BeginReflection(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs, GPUScene& scene,
                         float3 origin, uint32_t width, uint32_t samples, Span<const uint32_t> contributors, String& error);
    bool FinishReflection(FTexture& capture, Array<float, 9>& referenceSH, JobSystem* jobs, String& error);
    // Returns false on failure. Blocking finishes one submission. Async retires
    // ready submissions and queues up to two without waiting for the GPU.
    bool Advance(GPUScene& scene, String& error);
    bool Finish(FProbeVolume& result, String& error, FProbeDebug* debug = nullptr);
    [[nodiscard]] const char* StageName() const;
    [[nodiscard]] float CacheRSE() const;
    [[nodiscard]] float TargetCacheRSE() const;
    [[nodiscard]] uint64_t TracedPaths() const;
    [[nodiscard]] const FProbeDebug* Diagnostics() const; // Valid during the active bake.
    [[nodiscard]] FProbeConvergence Convergence() const;
    void Cancel();
    [[nodiscard]] float Progress() const; // Negative until target-driven training ends.
    [[nodiscard]] bool Active() const { return graph != nullptr; }
    [[nodiscard]] uint32_t InFlight() const; // Submitted batches not yet retired by Advance.
    [[nodiscard]] bool Complete() const;

private:
    static constexpr uint32_t chunk = 2048;
    ProbeBakeSettings settings{};
    GPUScene* source{};
    uint64_t key{};
    void BuildGraph(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs, GPUScene& scene,
                    Span<const uint32_t> contributors);
    struct State;
    struct Submission;
    bool Submit(Submission& submission, uint32_t slot);
    void Consume(Submission const& submission);
    Execution execution;
    UniquePtr<State> state;
    ResourceHandle readback{kInvalidHandle}, tasks{kInvalidHandle};
    UniquePtr<Renderer> graph;
};

bool BakeProbeVolume(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs, GPUScene& scene,
                     ProbeBakeSettings const& settings, FProbeVolume& result, String& error, FProbeDebug* debug = nullptr);
