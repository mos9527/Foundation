#pragma once
#include "../Rasterizer.hpp"

struct RasterDirectSamples
{
    ResourceHandle diffuse{kInvalidHandle};
    ResourceHandle specular{kInvalidHandle};
};

void BuildRasterRTScreenDenoise(RasterFeatureContext& ctx, ResourceHandle environmentSpecular, RasterDirectSamples direct,
                                bool diffuseEnabled, bool specularEnabled, ResourceHandle motionVectors);
