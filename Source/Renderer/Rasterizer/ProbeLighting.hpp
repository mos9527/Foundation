/**
 * @file
 * @brief Probe field bindings for diffuse shading and reflection occlusion.
 * @note References:
 *  - All-Frequency Precomputed Radiance Transfer for Glossy Objects
 *    - https://www.microsoft.com/en-us/research/publication/frequency-precomputed-radiance-transfer-glossy-objects/
 *  - Wang et al., All-Frequency Rendering of Dynamic, Spatially-Varying Reflectance
 *    - https://www.microsoft.com/en-us/research/wp-content/uploads/2009/12/sg.pdf
 */

#pragma once
#include "../Rasterizer.hpp"

ResourceHandle BuildProbeDebug(RasterFeatureContext const& ctx, RendererResources const& gpu, bool exactVisibility);
void BindProbeField(Renderer* renderer, PassHandle pass, RendererResources const& gpu,
                    ResourceHandle sampler, bool exactVisibility,
                    RHIPipelineStage stage = RHIPipelineStageBits::ComputeShader);
void CmdSetProbePipeline(Renderer* renderer, PassHandle pass, RHICommandList* cmd, RendererResources const& gpu);
uint32_t BindProbeAO(RasterFeatureContext const& ctx, PassHandle pass, Renderer* renderer);
RHITextureViewDesc ProbeGIView(uint32_t layers);
