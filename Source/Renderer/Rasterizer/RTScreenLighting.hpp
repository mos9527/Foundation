#pragma once
#include "../Froxel/Grid.hpp"
#include "../Rasterizer.hpp"

struct RasterDirectSamples
{
    ResourceHandle diffuse{kInvalidHandle};
    ResourceHandle specular{kInvalidHandle};
    RHIExtent2D extent{};
    PassHandle trace{kInvalidHandle};
    TemporalResourceHandle neeATFeedback;
    ResourceHandle observedDiffuse{kInvalidHandle}, observedSpecular{kInvalidHandle};
};

RasterDirectSamples BuildRasterDirect(RasterFeatureContext const& ctx, RendererResources const& gpu,
                                      ResourceHandle lutSampler, bool reconstructDirect);

struct RasterDirectOutput
{
    // Keep the filtered pair on the trace grid until composition unless another
    // consumer needs full-resolution radiance with material response applied.
    ResourceHandle diffuse{kInvalidHandle}, specular{kInvalidHandle};
    ResourceHandle debug{kInvalidHandle};
    bool needsUpsample{};
};

RasterDirectOutput ReconstructRasterDirect(RasterFeatureContext const& ctx, RendererResources const& gpu,
                                           RasterDirectSamples samples, ResourceHandle motion,
                                           ResourceHandle lutSampler, bool screenGI);

void BuildRasterScreenLighting(RasterFeatureContext& ctx, ResourceHandle environmentSpecular,
                               RasterDirectSamples direct, RasterDirectOutput filtered,
                               bool diffuseEnabled, bool specularEnabled, bool denoise,
                               ResourceHandle motionVectors, ResourceHandle lutSampler, ResourceHandle* sceneColor,
                               Froxel::Field fog);
