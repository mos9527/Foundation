#pragma once
#include "Renderer.hpp"

inline constexpr RHIResourceFormat kPTDenoiserNormalFormat = RHIResourceFormat::A2B10G10R10Unorm;
inline constexpr RHIResourceFormat kPTDenoiserGuideFormat = RHIResourceFormat::R16G16B16A16SignedFloat;
inline constexpr RHIResourceFormat kPTDenoiserDepthFormat = RHIResourceFormat::R32SignedFloat;

struct PTDenoiserGuides
{
    // Packed using the NRD SDK normal / roughness encoding.
    ResourceHandle normalRoughness{kInvalidHandle};
    ResourceHandle diffuseFactor{kInvalidHandle};
    ResourceHandle specularFactor{kInvalidHandle};
    // Positive axial view depth. Excluded samples are beyond the NRD denoising range.
    ResourceHandle linearDepth{kInvalidHandle};
    // Camera-only history is not valid for dynamic geometry/textures; spatial filtering still works.
    bool temporalSupported{true};
};

// Runs RELAX on demodulated diffuse/specular AOVs and restores their material factors.
// History is independent of accumulatedFrames. Increment globals->ptDenoiseHistoryEpoch
// on scene edits or camera cuts; perspective pinhole cameras can otherwise retain history.
void BuildPTDenoisePasses(Renderer* renderer, RendererUBO const* globals, RendererConfig const& cfg,
                          PTDenoiserGuides const& guides, RendererOutputs& outputs);
