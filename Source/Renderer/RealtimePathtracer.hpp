#include "Renderer.hpp"

/**
 * @brief Builds the Realtime PT RenderGraph for perspective and orthographic cameras.
 * Supply view and projection matrices matching cameraProjection. Post-processing applies depth of field.
 * @note AS updates through (@ref BuildGPUSceneAccelerationStructureUpdatePass) is already conditionally built by this
 * pass
 */
extern void BuildRealtimePathTracerRenderGraph(Renderer* renderer, RendererUBO* globals, RendererResources& gpu,
                                       RendererConfig const& cfg, RendererOutputs& out);
