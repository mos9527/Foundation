// Explore baked diffuse lighting in a series of rooms with a moving sphere.

// Bake with --save=rooms.fapv, then run with --load=rooms.fapv.
#define SDL_MAIN_HANDLED
#define FOUNDATION_EXAMPLES_IMPLEMENTATION
#include <Renderer/Rasterizer/ProbeBake.hpp>
#include "Probes/Example.hpp"

using namespace ProbeExample;

// Publish the volume alongside the geometry and lights on every scene update.
void Rooms::Commit(float sunAngle) const
{
    auto scene = gpu.BeginScene(9, 4, sun ? 3 : 2, false, 0, probes.IsValid() ? 1 : 0);
    Fill(scene, sunAngle);
    if (probes.IsValid())
        scene.probeVolumes[0] = probes;
    gpu.EndScene(scene);
}

String Rooms::PrepareProbes(ExampleVulkanContext& ctx, argh::parser const& args, FProbeVolume& volume, double& seconds)
{
    auto started = SDL_GetTicksNS();
    if (auto load = args.params().find("load"); load != args.params().end())
    {
        if (!LoadProbeVolume(load->second.c_str(), volume))
            return Format("Invalid or unreadable probe file {}", load->second.c_str());
    }
    else
    {
        // Bake the eight static surfaces. The moving sphere only receives light.
        ProbeBakeSettings settings{.grid = {{-4.01f, -.01f, -2.01f}, {4.01f, 3.01f, 2.01f}, {16, 7, 10}}};
        uint32_t contributors[9] = {1, 1, 1, 1, 1, 1, 1, 1, 0};
        settings.contributors = contributors;
        settings.visibility = !args["uniform"];
        settings.adaptive = settings.visibility && !args["visibility-only"];
        settings.precomputeRadianceTransfer = !args["no-prt"];
        if (auto it = args.params().find("guide"); it != args.params().end())
        {
            if (it->second == "uniform") settings.guide = ProbeGuide::Uniform;
            else if (it->second == "transport") settings.guide = ProbeGuide::Transport;
            else if (it->second == "relit") settings.guide = ProbeGuide::Relit;
            else if (it->second == "receiver") settings.guide = ProbeGuide::Receiver;
            else return "Use --guide=uniform, transport, relit or receiver.";
            if (!settings.precomputeRadianceTransfer && settings.guide != ProbeGuide::Uniform)
                return "Guided probe gathering requires PRT.";
        }
        settings.surfaceCache = !args["no-surface-cache"];
        settings.lightSamplerMode = args["uniform-lights"] ? LightSampler::Uniform : LightSampler::BVH;
        settings.sunHalfArc = settings.precomputeRadianceTransfer && sun ? 60.f : 0.f;
        settings.adaptiveSampling = !args["fixed"];
        args("samples", 4096) >> settings.samples;
        args("target-gather-rse", 0.f) >> settings.targetGatherRSE;
        args("max-gather-samples", std::max(settings.samples, settings.maxGatherSamples)) >> settings.maxGatherSamples;
        args("training-samples", 0) >> settings.trainingSamples;
        // Explicit sample budgets keep their fixed-training behavior unless an adaptive mode is requested.
        const bool perProbe = args["per-probe-rse"] ||
            (!args["stop-at-rse"] && !args["adaptive-training"] && !args["fixed-training"] &&
             !args.params().contains("training-samples"));
        settings.requiredConvergence = 0;
        if (perProbe)
        {
            args("required-convergence", 99) >> settings.requiredConvergence;
            if (!settings.requiredConvergence || settings.requiredConvergence > 100)
                return "Required convergence must be 1 to 100 percent.";
        }
        settings.stopAtCacheRSE = args["stop-at-rse"] || settings.requiredConvergence;
        settings.adaptiveTraining = settings.stopAtCacheRSE || args["adaptive-training"];
        args("initial-training-samples", ProbeBakeSettings::DefaultInitialTrainingSamples) >> settings.initialTrainingSamples;
        args("max-cell-samples", 0) >> settings.maxCellSamples;
        args("target-cache-rse", .1f) >> settings.targetCacheRSE;
        args("absolute-training-tolerance", ProbeBakeSettings::DefaultAbsoluteTrainingTolerance) >> settings.absoluteTrainingTolerance;
        args("seed", 0) >> settings.seed;
        args("budget", 0) >> settings.maxProbes;

        // Center the baked arc at noon, then preview at the requested sun angle.
        Commit(settings.sunHalfArc ? 0.f : angle);
        String error;
        FProbeDebug diagnostics;
        if (!BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, settings, volume, error, &diagnostics))
            return error.empty() ? String("Probe bake failed.") : error;
        relocated = std::count_if(diagnostics.relocations.begin(), diagnostics.relocations.end(),
                                  [](float3 p) { return p != float3(0); });
    }
    seconds = double(SDL_GetTicksNS() - started) * 1e-9;

    // Optionally resolve relightable probes to a static field under the current lights.
    if (args["freeze"])
    {
        Commit();
        if (!gpu.FreezeProbes(volume))
            return "Freezing sun transfer requires one directional light.";
    }
    if (auto save = args.params().find("save");
        save != args.params().end() && !SaveProbeVolume(save->second.c_str(), volume))
        return Format("Could not save probes to {}", save->second.c_str());
    if (gpu.Upload(volume, probes) != GPUScene::Result::Ready)
        return "Could not upload diffuse probes.";
    Commit();
    return {};
}
