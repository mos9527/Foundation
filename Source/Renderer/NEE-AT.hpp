#pragma once
#include "Renderer.hpp"

// One previous-frame light ID and contribution per 4x2 stratum. Ignore partial
// tiles at the right/bottom edges. A tiny binding keeps the same shader layout
// for the unguided specialization without allocating a screen-sized history.
struct LightFeedback
{
    TemporalResourceHandle samples;
    RHIExtent2D size;
    bool enabled{};
    LightFeedback() = default;
    uint64_t lastFrame{UINT64_MAX};
    uint32_t lastLights{}, lastClusters{};

    LightFeedback(Renderer* r, RHIExtent2D extent, bool active) : size(extent), enabled(active)
    {
        uint64_t tiles = active ? uint64_t(size.x / 8) * (size.y / 8) : 0;
        samples = r->CreateTemporalResource("NEE-AT light feedback",
            RHIBufferDesc{.usage = RHIBufferUsageBits::StorageBuffer, .size = tiles ? tiles * 8 * sizeof(uint2) : sizeof(uint2)});
    }

    void Bind(Renderer* r, PassHandle pass, bool ser) const
    {
        auto stage = ser ? RHIPipelineStageBits::RayTracingShader : RHIPipelineStageBits::ComputeShader;
        r->BindBufferStorageRead(pass, samples.Previous(), stage, "previousLights");
        r->BindBufferUnordered(pass, samples.Current(), stage, "feedbackLights");
        r->BindPushConstant(pass, ser ? RHIShaderStageBits::RayGeneration : RHIShaderStageBits::Compute, 0, sizeof(uint4));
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
