#pragma once
#include "DrawQueue.hpp"

PassHandle CaptureFrontLayer(Renderer* renderer, RendererResources const& gpu, RendererOutputs& out,
                             ResourceHandle sampler, Span<const RasterDrawQueue> queues, bool checkMatches);
void VisualizeFrontMatches(Renderer* renderer, RendererOutputs& out);
