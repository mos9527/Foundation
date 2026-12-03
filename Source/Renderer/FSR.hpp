#pragma once
#include "Postprocess.hpp"

namespace Postprocess
{
    // FSR jitter is the projected image displacement in top-left-origin render pixels.
    float2 FSRJitter(uint64_t frame, uint32_t renderWidth, uint32_t outputWidth);
    struct FSRConfig
    {
        RendererUBO const* globals;
        RHIExtent2D outputExtent;
        float const* frameSeconds;
    };
    Feature FSRFeature(FSRConfig const* config);
    void BuildFSRUpscale(FeatureContext& ctx, RendererUBO const* globals, RHIExtent2D outputExtent,
                         float const* frameSeconds);
} // namespace Postprocess
