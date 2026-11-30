#pragma once
#include "Renderer.hpp"

inline constexpr RHIResourceFormat kRelaxNormalFormat = RHIResourceFormat::A2B10G10R10Unorm;
inline constexpr RHIResourceFormat kRelaxDepthFormat = RHIResourceFormat::R32SignedFloat;

struct RelaxGuides
{
    ResourceHandle normalRoughness{kInvalidHandle}; // NRD normal, roughness and material ID encoding
    ResourceHandle linearDepth{kInvalidHandle};    // Positive axial depth; excluded pixels exceed the denoising range
    bool temporalSupported{true};                  // Zero world-space motion is valid for static geometry only
};

enum class RelaxCamera { Pathtracer, Raster };

// Filters nonnegative, demodulated incident radiance with world-space hit distance in alpha.
// Callers composite the resulting radiance with their own material and direct-light terms.
void BuildRelaxPass(Renderer* renderer, RendererUBO const* globals, RendererConfig const& cfg,
                    RelaxGuides const& guides, RendererOutputs& signals, RelaxCamera camera);
