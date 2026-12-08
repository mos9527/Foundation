#pragma once
#include "../Renderer.hpp"

struct ProbeBakeSettings
{
    FProbeGrid grid{};
    uint32_t samples{4096};
    uint32_t bounces{4};
    uint32_t seed{};
    uint32_t batchSize{64};
    // One entry per committed instance. Empty selects static mesh geometry.
    Span<const uint32_t> contributors{};
    bool visibility{}, adaptive{}, adaptiveSampling{}, filter{};
    bool precomputeRadianceTransfer{
        true}; // Sky relighting and directional sky visibility. Disable for fixed diffuse SH.
    bool surfaceCache{true}; // Bake-only, biased reuse of indirect diffuse transfer at the first surface.
    LightSampler lightSamplerMode{LightSampler::BVH};
    uint32_t subdivisionLevels{1}; // Adaptive layouts support one or two 3x steps.
    uint32_t maxProbes{}; // Zero allows up to four times the base count.
    float sunHalfArc{}; // Degrees either side of the single directional light, zero keeps it fixed.
};

// Advance between scene commits, on the render thread. Each step finishes one bounded
// batch before returning, so cancellation and scene replacement never leave borrowed GPU work.
class ProbeBake
{
public:
    ProbeBake();
    ~ProbeBake();
    ProbeBake(ProbeBake const&) = delete;
    ProbeBake& operator=(ProbeBake const&) = delete;
    bool Begin(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs, GPUScene& scene,
               ProbeBakeSettings const& settings, String& error);
    bool Advance(GPUScene& scene, String& error);
    bool Finish(FProbeVolume& result, String& error);
    void Cancel();
    [[nodiscard]] float Progress() const;
    [[nodiscard]] bool Active() const { return graph != nullptr; }
    [[nodiscard]] bool Complete() const;

private:
    static constexpr uint32_t chunk = 2048;
    ProbeBakeSettings settings{};
    GPUScene* source{};
    uint64_t key{};
    struct State;
    UniquePtr<State> state;
    ResourceHandle readback{kInvalidHandle}, tasks{kInvalidHandle};
    UniquePtr<Renderer> graph;
};

bool BakeProbeVolume(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs, GPUScene& scene,
                     ProbeBakeSettings const& settings, FProbeVolume& result, String& error);
