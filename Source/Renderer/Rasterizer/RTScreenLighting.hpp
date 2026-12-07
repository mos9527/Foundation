#pragma once
#include "../Rasterizer.hpp"

struct RasterDirectSamples
{
    ResourceHandle diffuse{kInvalidHandle};
    ResourceHandle specular{kInvalidHandle};
    PassHandle trace{kInvalidHandle};
};

RasterDirectSamples BuildRasterDirect(RasterFeatureContext const& ctx, ResourceHandle lutSampler);

// Supplying motion vectors enables RELAX between tracing and composition.
void BuildRasterRTScreenLighting(RasterFeatureContext& ctx, ResourceHandle environmentSpecular,
                                 RasterDirectSamples direct, bool diffuseEnabled, bool specularEnabled,
                                 ResourceHandle motionVectors, ResourceHandle lutSampler);
