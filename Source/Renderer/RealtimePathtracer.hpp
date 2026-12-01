#include "Renderer.hpp"

/**
 * @brief Builds the RenderGraph for the Realtime PT using a perspective pinhole camera.
 * Supply perspective view/projection matrices. Lens parameters are consumed by post-processing.
 * @note AS updates through (@ref BuildGPUSceneAccelerationStructureUpdatePass) is already conditionally built by this
 * pass
 */
extern void BuildRealtimePathTracerRenderGraph(Renderer* renderer, RendererUBO* globals, RendererResources& gpu,
                                       RendererConfig const& cfg, RendererOutputs& out);
