#pragma once
#include "Relax.hpp"

inline constexpr RHIResourceFormat kPTDenoiserGuideFormat = RHIResourceFormat::R16G16B16A16SignedFloat;

struct PTDenoiserGuides
{
    RelaxGuides surface;
    ResourceHandle diffuseFactor{kInvalidHandle};
    ResourceHandle specularFactor{kInvalidHandle};
};

// Runs RELAX on demodulated diffuse/specular AOVs and restores their material factors.
// History is independent of accumulatedFrames. Increment globals->ptDenoiseHistoryEpoch
// on scene edits or camera cuts; perspective pinhole cameras can otherwise retain history.
void BuildPTDenoisePasses(Renderer* renderer, RendererResources const& gpu, RendererUBO const* globals,
                          RendererConfig const& cfg, PTDenoiserGuides const& guides, RendererOutputs& outputs);
