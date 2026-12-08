#pragma once
#include "Renderer.hpp"
#include "RenderFeature.hpp"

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
    ResourceHandle tlas{kInvalidHandle};
    ResourceHandle gbuffer0{kInvalidHandle};
    ResourceHandle gbuffer1{kInvalidHandle};
    ResourceHandle gbuffer2{kInvalidHandle};
    ResourceHandle depth{kInvalidHandle};
    ResourceHandle instanceID{kInvalidHandle};
    TemporalResourceHandle hiz{};
    ResourceHandle hizSampler{kInvalidHandle};
    // Positive view-space distance. Mip 0 uses framebuffer pixel coordinates; each higher
    // mip holds the nearest surface in an aligned 2^m tile. Sky and padding are +infinity.
    ResourceHandle screenHiZ{kInvalidHandle};
    ResourceHandle diffuse{kInvalidHandle};
    ResourceHandle specular{kInvalidHandle};
    ResourceHandle ambientOcclusion{kInvalidHandle};
    RHIResourceFormat ambientFormat{RHIResourceFormat::R16Unorm};
};

using RasterFeature = RenderFeature<RasterFeatureContext, RasterInjectionPoint::BeforeLighting>;
using RasterEffectCallback = RasterFeature::Callback;

/**
 * @brief Builds the RenderGraph for the Raster renderer.
 * @note AS updates through (@ref BuildGPUSceneAccelerationStructureUpdatePass) is already conditionally built by this
 * pass
 */
extern void BuildRasterRenderGraph(Renderer* renderer, RendererUBO* globals, RendererResources& gpu,
                                   RendererConfig const& cfg, RendererOutputs& out, Span<const RasterFeature> features);
