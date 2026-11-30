#pragma once
#include "../Rasterizer.hpp"

struct RasterDiffuseSettings
{
    uint32_t bounces, samples;
    float maxDistance, originBias, depthTolerance, screenFade, strength;
};
static_assert(sizeof(RasterDiffuseSettings) == 28);

RasterDiffuseSettings MakeRasterDiffuseSettings(RendererConfig const& cfg);
void BindRasterDiffuseSurface(RasterFeatureContext const& ctx, PassHandle pass, Renderer* renderer);
void BindRasterScreenTraceScene(RasterFeatureContext const& ctx, PassHandle pass, Renderer* renderer,
                                ResourceHandle materialSampler);
void BuildRasterRTScreenIndirect(RasterFeatureContext& ctx);
