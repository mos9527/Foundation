#pragma once
#include "Renderer.hpp"

// Transient per-pixel observations are reduced to eight weighted IDs per tile.
// The first uint2 stores the producing frame's grid shift. Allow 7 pixels
// of padding in either dimension. Unguided pipelines only bind a dummy.
struct LightFeedback
{
    TemporalResourceHandle samples;
    ResourceHandle observations;
    RHIExtent2D size;
    bool enabled{};
    LightFeedback() = default;
    uint64_t lastFrame{UINT64_MAX};
    uint32_t lastLights{}, lastClusters{};

    // Keep the common one-candidate shader free of the candidate reservoir.
    // All counts above one share the same pipeline and read the live count.
    uint32_t PathTraceOptions(RendererUBO const& view) const
    {
        if (!enabled) return 0u;
        return to_integer(PTCompileOptionsBits::NEEAT) |
               (view.neeATCandidates > 1u ? to_integer(PTCompileOptionsBits::ResampleNEE) : 0u);
    }

    LightFeedback(Renderer* r, RHIExtent2D extent, bool active) : size(extent), enabled(active)
    {
        uint64_t tiles = active ? uint64_t((size.x + 14) / 8) * ((size.y + 14) / 8) : 0;
        if (active)
            observations = r->CreateResource("NEE-AT observations",
                RHIBufferDesc{.usage = RHIBufferUsageBits::StorageBuffer, .size = uint64_t(size.x) * size.y * sizeof(uint2)});
        samples = r->CreateTemporalResource("NEE-AT light feedback",
            RHIBufferDesc{.usage = RHIBufferUsageBits::StorageBuffer, .size = (1 + tiles * 8) * sizeof(uint2)});
    }

    void Bind(Renderer* r, PassHandle pass, bool ser) const
    {
        auto stage = ser ? RHIPipelineStageBits::RayTracingShader : RHIPipelineStageBits::ComputeShader;
        r->BindBufferStorageRead(pass, samples.Previous(), stage, "previousLights");
        r->BindBufferUnordered(pass, enabled ? observations : samples.Current(), stage, "feedbackLights");
        r->BindPushConstant(pass, ser ? RHIShaderStageBits::RayGeneration : RHIShaderStageBits::Compute, 0, sizeof(uint4));
    }

    void Reduce(Renderer* renderer, RendererUBO const* view, RHIDeviceQueueType queue, bool const* paused = nullptr) const
    {
        if (!enabled) return;
        renderer->CreatePass("NEE-AT build proposals", queue, 0,
            [=, *this](PassHandle pass, Renderer* r)
            {
                r->MakePassUncullable(pass);
                r->BindShader(pass, RHIShaderStageBits::Compute, "main",
                              r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSNEEAT.spv"));
                r->BindBufferStorageRead(pass, observations, RHIPipelineStageBits::ComputeShader, "observations");
                r->BindBufferUnordered(pass, samples.Current(), RHIPipelineStageBits::ComputeShader, "proposals");
                r->BindPushConstant(pass, RHIShaderStageBits::Compute, 0, sizeof(uint4));
            },
            [=, *this, initialized = false](PassHandle pass, Renderer* r, RHICommandList* cmd) mutable
            {
                if (initialized && paused && *paused) return;
                initialized = true;
                uint32_t options = (view->neeATJitter ? 1u : 0u) | (view->neeATTopUp ? 2u : 0u);
                r->CmdSetPipeline(pass, cmd);
                r->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, 0,
                                     uint4(size.x, size.y, view->frameNumber, options));
                r->CmdDispatch(pass, cmd, {((size.x + 14) / 8) * 8, (size.y + 14) / 8, 1});
            });
    }

    void Begin(Renderer* r, PassHandle pass, RHICommandList* cmd, bool ser, RendererUBO const& view, uint32_t localCount)
    {
        bool valid = enabled && r->IsPreviousValid(samples) && lastFrame != UINT64_MAX && r->GetFrame() == lastFrame + 1 &&
                     view.lights.count == lastLights && view.emissiveClusters.count == lastClusters;
        r->CmdSetPushConstant(pass, cmd, ser ? RHIShaderStageBits::RayGeneration : RHIShaderStageBits::Compute, 0,
                              uint4(size.x, size.y, valid, localCount));
        lastFrame = r->GetFrame();
        lastLights = view.lights.count;
        lastClusters = view.emissiveClusters.count;
    }
};
