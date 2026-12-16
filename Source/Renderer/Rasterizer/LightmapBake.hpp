#pragma once
#include <Resource/Lightmap.hpp>
#include "../Renderer.hpp"

// Keep the scene and receiver span alive and unchanged until Finish or Cancel.
// Advance polls submitted GPU work by default. Progress counts retired samples.
class LightmapBake
{
public:
    LightmapBake();
    ~LightmapBake();
    LightmapBake(LightmapBake const&) = delete;
    LightmapBake& operator=(LightmapBake const&) = delete;
    bool Begin(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs, GPUScene& scene,
               Span<const FLightmapSurface> surfaces, FLightmap const& map, String& error);
    bool Advance(GPUScene& scene, String& error, bool wait = false);
    [[nodiscard]] double Progress() const;
    [[nodiscard]] bool Complete() const;
    void Finish(FLightmap& map);
    void Cancel();

private:
    struct State;
    UniquePtr<State> state;
};

// Blocking, fixed-sample reference bake. The caller supplies receiver coverage,
// bindings and settings. Uncovered texels stay black until chart padding.
bool BakeLightmap(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs, GPUScene& scene,
                  Span<const FLightmapSurface> surfaces, FLightmap& map, String& error);
