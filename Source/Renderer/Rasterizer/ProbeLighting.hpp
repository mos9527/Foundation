#pragma once
#include "../Rasterizer.hpp"

ResourceHandle BuildProbeDebug(RasterFeatureContext const& ctx, RendererResources const& gpu, bool exactVisibility);
void BindProbeField(Renderer* renderer, PassHandle pass, RendererResources const& gpu,
                    ResourceHandle sampler, bool exactVisibility);
void CmdSetProbePipeline(Renderer* renderer, PassHandle pass, RHICommandList* cmd, RendererResources const& gpu);
uint32_t BindProbeAO(RasterFeatureContext const& ctx, PassHandle pass, Renderer* renderer);
RHITextureViewDesc ProbeGIView(uint32_t layers);
