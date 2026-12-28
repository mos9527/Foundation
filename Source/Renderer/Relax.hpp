#pragma once
#include "Renderer.hpp"

inline constexpr RHIResourceFormat kRelaxNormalFormat = RHIResourceFormat::A2B10G10R10Unorm;
inline constexpr RHIResourceFormat kRelaxDepthFormat = RHIResourceFormat::R32SignedFloat;

struct RelaxGuides
{
    ResourceHandle normalRoughness{kInvalidHandle}; // NRD normal, roughness and material ID encoding
    ResourceHandle linearDepth{kInvalidHandle};    // Positive axial depth; excluded pixels exceed the denoising range
    RHIExtent2D pixelStep{1, 1};                   // Render-pixel spacing of these guides and their motion vectors
};

enum class RelaxCamera { Pathtracer, Raster };

// Filters nonnegative, demodulated incident radiance with world-space hit distance in alpha.
// An absent diffuse or specular handle selects single-signal RELAX and stays absent on output.
// signals.motionVectors supplies previous-minus-current UVs. Callers composite the filtered radiance.
void BuildRelaxPass(Renderer* renderer, GPUScene const& scene, RendererUBO const* globals, RendererConfig const& cfg,
                    RelaxGuides const& guides, RendererOutputs& signals, RelaxCamera camera);
