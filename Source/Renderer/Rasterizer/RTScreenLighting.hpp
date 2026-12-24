#pragma once
#include "../Rasterizer.hpp"

struct RasterDirectSamples
{
    ResourceHandle diffuse{kInvalidHandle};
    ResourceHandle specular{kInvalidHandle};
    RHIExtent2D extent{};
    PassHandle trace{kInvalidHandle};
    TemporalResourceHandle neeATFeedback;
};

RasterDirectSamples BuildRasterDirect(RasterFeatureContext const& ctx, RendererResources const& gpu, ResourceHandle lutSampler);

// Supplying motion vectors enables RELAX between tracing and composition.
void BuildRasterScreenLighting(RasterFeatureContext& ctx, ResourceHandle environmentSpecular,
                                 RasterDirectSamples direct, bool diffuseEnabled, bool specularEnabled,
                                 ResourceHandle motionVectors, ResourceHandle lutSampler, ResourceHandle* sceneColor);
