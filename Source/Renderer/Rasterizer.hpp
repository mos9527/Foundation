/**
 * @file
 * @brief Raster passes and lighting resources.
 * @note References:
 *  - The Visibility Buffer and Bindless Texturing for Deferred Rendering and Decals, for comparison with the G-buffer
 *    - https://jcgt.org/published/0002/02/04/
 *    - https://therealmjp.github.io/posts/bindless-texturing-for-deferred-rendering-and-decals/
 *  - Nanite geometry processing and programmable rasterization
 *    - https://advances.realtimerendering.com/s2021/Karis_Nanite_SIGGRAPH_Advances_2021_final.pdf
 *    - https://www.unrealengine.com/en-US/tech-blog/bringing-nanite-to-fortnite-battle-royale-in-chapter-4
 */

#pragma once
#include "Renderer.hpp"
#include "RenderFeature.hpp"

// Raw RT and screen-space signals store visibility or hit distance in alpha.
inline constexpr auto kRasterSignalFormat = RHIResourceFormat::R16G16B16A16SignedFloat;

inline RHIExtent2D RasterLightingExtent(RHIExtent2D extent, uint32_t percent)
{
    percent = std::clamp(percent, 1u, 100u);
    return {(extent.x * percent + 99u) / 100u, (extent.y * percent + 99u) / 100u};
}

enum class RasterInjectionPoint : uint8_t
{
    AfterGBuffer,
    BeforeLighting,
    AfterLighting,
};

struct RasterFeatureContext
{
    Renderer* renderer{nullptr};
    RendererUBO* globals{nullptr};
    GPUScene* gpu{nullptr};
    RendererConfig const* cfg{nullptr}; // Valid during graph construction. Capture pass settings by value for recording.
    RHIExtent2D extent{0u, 0u};
    ResourceHandle globalUBO{kInvalidHandle};
    ResourceHandle primitiveBuffer{kInvalidHandle};
    ResourceHandle dynamicPrimitiveBuffer{kInvalidHandle};
    ResourceHandle instanceBuffer{kInvalidHandle};
    ResourceHandle materialBuffer{kInvalidHandle};
    ResourceHandle lightBuffer{kInvalidHandle};
    ResourceHandle reflectionProbeBuffer{kInvalidHandle};
    ResourceHandle tlas{kInvalidHandle};
    ResourceHandle gbuffer0{kInvalidHandle};
    ResourceHandle gbuffer1{kInvalidHandle};
    ResourceHandle gbuffer2{kInvalidHandle};
    ResourceHandle depth{kInvalidHandle};
    ResourceHandle instanceID{kInvalidHandle};
    ResourceHandle motionVectors{kInvalidHandle};
    ResourceHandle previousPoseBuffer{kInvalidHandle};
    TemporalResourceHandle hiz{};
    ResourceHandle hizSampler{kInvalidHandle};
    // Positive view-space distance. Mip 0 uses framebuffer pixel coordinates; each higher
    // mip holds the nearest surface in an aligned 2^m tile. Sky and padding are +infinity.
    ResourceHandle screenHiZ{kInvalidHandle};
    ResourceHandle diffuse{kInvalidHandle};
    ResourceHandle specular{kInvalidHandle};
    RHIResourceFormat aovFormat{RHIResourceFormat::R16G16B16A16SignedFloat};
    ResourceHandle ambientOcclusion{kInvalidHandle};
    ResourceHandle probeGI{kInvalidHandle}; // Optional screen-space diffuse and reflection layers.
    RHIResourceFormat ambientFormat{RHIResourceFormat::R16Unorm};
    ResourceHandle gtaoHalf{kInvalidHandle};
    PassHandle gtaoUpsample{kInvalidHandle};
    RHIDeviceQueueType gtaoQueue{RHIDeviceQueueType::Compute};
};

using RasterFeature = RenderFeature<RasterFeatureContext, RasterInjectionPoint::BeforeLighting>;
using RasterEffectCallback = RasterFeature::Callback;

// Diagnostic resources belong to the current render graph. Request before graph setup.
struct RasterMaterialCapture
{
    ResourceHandle counts{kInvalidHandle}, commands{kInvalidHandle}, tiles{kInvalidHandle};
    ResourceHandle writes{kInvalidHandle}, visibility{kInvalidHandle};
};

/**
 * @brief Builds the RenderGraph for the Raster renderer. Requires mesh shader support.
 * @param sceneColor Optional request for the final diffuse + specular sum. Returns
 * kInvalidHandle when a later lighting pass requires composing the sum separately.
 * @note AS updates through (@ref BuildGPUSceneAccelerationStructureUpdatePass) is already conditionally built by this
 * pass
 */
extern void BuildRasterRenderGraph(Renderer* renderer, RendererUBO* globals, RendererResources& gpu,
                                   RendererConfig const& cfg, RendererOutputs& out, Span<const RasterFeature> features,
                                   ResourceHandle* sceneColor = nullptr);
