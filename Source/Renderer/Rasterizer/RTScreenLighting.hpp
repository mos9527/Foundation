#pragma once
#include "../Rasterizer.hpp"

struct RasterDirectSamples
{
    ResourceHandle diffuse{kInvalidHandle};
    ResourceHandle specular{kInvalidHandle};
    RHIExtent2D extent{};
    PassHandle trace{kInvalidHandle};
    TemporalResourceHandle neeATFeedback;
    ResourceHandle observedDiffuse{kInvalidHandle}, observedSpecular{kInvalidHandle};
    uint32_t streams{1}; // At sparse rates, local and directional lights advance independently.
};

RasterDirectSamples BuildRasterDirect(RasterFeatureContext const& ctx, RendererResources const& gpu, ResourceHandle lutSampler);

struct RasterDirectRadiance
{
    ResourceHandle diffuse{kInvalidHandle}, specular{kInvalidHandle}; // Full-resolution, remodulated RGB.
    ResourceHandle debug{kInvalidHandle};
};

RasterDirectRadiance ReconstructRasterDirect(RasterFeatureContext const& ctx, RendererResources const& gpu,
                                             RasterDirectSamples samples, ResourceHandle motion, ResourceHandle lutSampler);

void BuildRasterScreenLighting(RasterFeatureContext& ctx, ResourceHandle environmentSpecular,
                                 RasterDirectSamples direct, RasterDirectRadiance radiance,
                                 bool diffuseEnabled, bool specularEnabled, bool denoise,
                                 ResourceHandle motionVectors, ResourceHandle lutSampler, ResourceHandle* sceneColor);
