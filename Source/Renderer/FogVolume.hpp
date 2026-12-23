/**
 * @file
 * @brief Volumetric lighting and composition.
 * @note References:
 *  - Frostbite, Physically Based and Unified Volumetric Rendering (SIGGRAPH 2015)
 *    - https://advances.realtimerendering.com/s2015/Frostbite%20PB%20and%20unified%20volumetrics.pptx
 */

#pragma once
#include "Renderer.hpp"

void CullFogVolumes(RendererUBO& view, GPUScene const& scene, float range);
void AllocateFogOutputs(Renderer* renderer, RendererOutputs& outputs);

// Composite single scattering over linear surface AOVs. The original inputs may be retained
// by the surface denoiser or reused while tracing is paused, so publish new output handles.
namespace Froxel { struct Field; }
enum class FogComposite { Standalone, Lighting };
void BuildFogVolumePass(Renderer* renderer, RendererResources const& scene, RendererConfig const& config,
                        bool traceShadows, RendererOutputs& outputs, Froxel::Field* surfaceFog = nullptr,
                        FogComposite composite = FogComposite::Standalone);
