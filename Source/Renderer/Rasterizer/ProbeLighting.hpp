#pragma once
#include "../Rasterizer.hpp"

void BuildProbeLighting(RasterFeatureContext& ctx, RendererResources const& gpu, bool exactVisibility, bool normalizeReflections);

void BindReflectionProbes(RasterFeatureContext const& ctx, PassHandle pass, Renderer* renderer);
