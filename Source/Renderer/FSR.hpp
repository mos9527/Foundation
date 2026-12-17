/**
 * @file
 * @brief FidelityFX Super Resolution upscaling and jitter.
 * @note References:
 *  - AMD frame interpolation and swapchain integration, separate from the upscaler used here
 *    - https://gpuopen.com/manuals/fidelityfx_sdk/techniques/frame-interpolation/
 *    - https://gpuopen.com/manuals/fidelityfx_sdk/techniques/frame-interpolation-swap-chain/
 */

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
