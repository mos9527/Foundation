/**
 * @file
 * @brief Volumetric lighting and composition.
 * @note References:
 *  - Frostbite, Physically Based and Unified Volumetric Rendering (SIGGRAPH 2015)
 *    - https://advances.realtimerendering.com/s2015/Frostbite%20PB%20and%20unified%20volumetrics.pptx
 */

#pragma once
#include "Froxel/Grid.hpp"

void CullFogVolumes(RendererUBO& view, GPUScene const& scene, float range, float startDistance = 0.f);
void AllocateFogOutputs(Renderer* renderer, RendererOutputs& outputs);

// A raster grid can use the local-light tree even with Sun Only surface shadows or no RT.
inline bool RasterFogUsesLightBVH(RendererConfig const& config)
{
    return config.froxel.EffectiveRasterLights() == RasterFogLights::SampleOneLocal &&
           config.rasterLightSampler == LightSampler::BVH;
}

// Composite single scattering over linear surface AOVs. The original inputs may be retained
// by the surface denoiser or reused while tracing is paused, so publish new output handles.
enum class FogComposite { Standalone, Lighting };
void BuildFogVolumePass(Renderer* renderer, RendererUBO const* globals, RendererResources const& scene,
                        RendererConfig const& config, bool traceShadows, RendererOutputs& outputs,
                        Froxel::DepthPyramid hiz = {}, Froxel::Field* surfaceFog = nullptr,
                        FogComposite composite = FogComposite::Standalone);
