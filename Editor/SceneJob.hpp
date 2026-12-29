#pragma once
#include "Scene.hpp"

namespace Editor
{
    class ProjectLibrary;
    int RunSceneJob(const char* document, const char* job);

    struct BakeTargets
    {
        bool probes{}, reflections{}, lightmap{};
    };
    struct SceneCapture
    {
        String path;
        int camera{};
        RHIExtent2D size{960, 540};
        uint32_t samples{16};
        SceneData const* play{};
    };
    bool RunOffline(SceneData& data, SharedPtr<ProjectLibrary> const& library, BakeTargets targets,
                    SceneCapture const& capture, String& error);
    bool RenderOffline(Scene& scene, RHIApplicationScopedHandle<RHIDevice> const& device, PipelineCache& cache,
                       JobSystem* jobs, SceneCapture const& capture, String& error);
    bool BakeOfflineLightmap(Scene& scene, RHIApplicationHandle<RHIDevice> device, PipelineCache& cache,
                             JobSystem* jobs, String& error);
    FProbeGrid FitProbeBounds(SceneData const& scene, FProbeGrid grid);
    ProbeBakeSettings ProbeSettings(SceneProbes const& settings, SceneProbeLayout const& layout);
} // namespace Editor
