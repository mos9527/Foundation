#pragma once
#include "../Rasterizer.hpp"

// Allocated when screen reflections are enabled. The radiance pyramid includes resolved diffuse GI.
struct RasterReflectionResources
{
    ResourceHandle radiance{kInvalidHandle}; // Raw half-res lighting; SPD sampling source for GGX prefilter
    ResourceHandle environmentSpecular{kInvalidHandle};
    uint32_t mipLevels{0u};
};

RasterReflectionResources CreateRasterReflectionResources(Renderer* renderer, RHIExtent2D extent, bool prefilter);
void BuildRasterRTScreenReflections(RasterFeatureContext& ctx, RasterReflectionResources resources);
