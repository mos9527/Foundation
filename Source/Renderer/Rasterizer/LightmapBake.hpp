#pragma once
#include <Resource/Lightmap.hpp>
#include "../Renderer.hpp"

// Blocking, fixed-sample reference bake. The caller supplies receiver coverage,
// bindings and settings. Uncovered texels stay black until chart padding.
bool BakeLightmap(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs, GPUScene& scene,
                  Span<const FLightmapSurface> surfaces, FLightmap& map, String& error);
