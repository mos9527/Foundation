#pragma once
#include "DrawQueue.hpp"

PassHandle CaptureFrontLayer(Renderer* renderer, RendererUBO const* globals, RendererResources const& gpu,
                             RendererConfig const& cfg, RendererOutputs& out, ResourceHandle sampler,
                             Span<const RasterDrawQueue> queues, bool shadows);
void VisualizeFrontMatches(Renderer* renderer, RendererOutputs& out);
