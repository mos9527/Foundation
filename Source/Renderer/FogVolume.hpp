#pragma once
#include "Renderer.hpp"

// Composite single scattering over linear surface AOVs. The original inputs may be retained
// by the surface denoiser or reused while tracing is paused, so publish new output handles.
void BuildFogVolumePass(Renderer* renderer, RendererResources const& scene, RendererConfig const& config,
                        bool traceShadows, RendererOutputs& outputs);
