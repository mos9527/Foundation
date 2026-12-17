#define SDL_MAIN_HANDLED
#define FOUNDATION_EXAMPLES_IMPLEMENTATION
#include "Lightmap.hpp"
#include <Renderer/Rasterizer/LightmapBake.hpp>

void SetLightmapLights(Asset::FImportedScene const& scene, Span<GSLight> lights)
{
    lights[0] = {.flags = kGSLightTypeEnvironment, .color = scene.environment, .power = scene.environmentPower};
    for (size_t i = 0; i < scene.lights.size(); ++i)
    {
        auto& source = scene.lights[i];
        auto& light = lights[i + 1];
        light = source.light;
        auto& w = scene.nodes[source.node].world;
        light.position = float3(w[3]);
        light.direction = normalize(-float3(w[2]));
        light.power = source.EffectivePower();
        uint32_t type = light.flags & kGSLightTypeMask;
        if (type == kGSLightTypeRect || type == kGSLightTypeDisk)
        {
            float3 u(w[0]), v(-w[1]);
            bool disk = type == kGSLightTypeDisk;
            float a = std::max(1.e-6f, length(u) * light.params.x), b = std::max(1.e-6f, length(v) * light.params.y);
            light.dpdu = normalize(u) * (disk ? 1.f : a);
            light.dpdv = normalize(v) * (disk ? 1.f : b);
            light.params = {a, b, 0, 0};
            if (source.normalizePower)
                light.power /= pi<float>() * (disk ? pi<float>() : 4.f) * a * b;
        }
    }
}

bool BakeGltfLightmap(Asset::FImportedScene& scene, GPUScene& gpu, ExampleVulkanContext& ctx,
                      argh::parser const& args, String& error)
{
    auto& path = args.params().at("bake-lightmap");
    FLightmap map;
    if (!(args("size", 512) >> map.size) || !map.size || map.size > FLightmap::MaxSize ||
        !(args("samples", 256) >> map.samples) || !map.samples || map.samples > (1u << 20) ||
        !(args("bounces", 3) >> map.bounces) || map.bounces > 16)
    {
        error = "Use --size=1..4096, --samples=1..1048576 and --bounces=0..16.";
        return false;
    }
    map.indirectOnly = args["indirect-only"];
    LightmapBakeSettings settings;
    settings.surfaceCache = args["surface-cache"];
    settings.guidedGather = !args["no-guided-gather"];
    settings.guideFeedback = settings.guidedGather && !args["no-guide-feedback"];
    if (!(args("training-samples", settings.trainingSamples) >> settings.trainingSamples) ||
        !(args("target-cache-rse", settings.targetCacheRSE) >> settings.targetCacheRSE) ||
        !(args("cache-cell-size", 0.f) >> settings.cellSize) ||
        !(args("target-gather-rse", 0.f) >> settings.targetGatherRSE) ||
        !(args("min-samples", std::min(map.samples, settings.minSamples)) >> settings.minSamples) ||
        !(args("absolute-gather-error", settings.absoluteError) >> settings.absoluteError))
    {
        error = "Invalid lightmap cache or adaptive sampling settings.";
        return false;
    }
    Vector<FLightmapSurface> surfaces(GLOBAL_ALLOC);
    using Layout = Asset::LightmapLayout;
    auto layout = args["unwrap"] ? Layout::Unwrap : args["grid"] ? Layout::Grid : Layout::Auto;
    auto prepare = SDL_GetTicksNS();
    if (!Asset::PrepareLightmap(scene, layout, map, surfaces, error))
        return false;
    auto start = SDL_GetTicksNS();
    Println("Prepared {} layout and rasterized {}x{} in {:.3f} s. Coverage {:.1f}%.",
            map.meshLocal      ? "mesh-local UV1 rectangles"
                : args["grid"] ? "UV1 grid"
                               : "UV1",
            map.size, map.size, (start - prepare) * 1.e-9, 100.0 * surfaces.size() / (map.size * map.size));
    LightmapBakeStats stats;
    if (!BakeLightmap(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, surfaces, map, error, settings, &stats))
        return false;
    Asset::PadLightmap(map, surfaces);
    if (!SaveLightmap(path.c_str(), map))
    {
        error = Format("Cannot write lightmap {}.", path.c_str());
        return false;
    }
    if (stats.trainingPaths)
        Println("Surface cache: {} initial paths, {} refinement paths, {} reused paths ({:.2f}%).", stats.trainingPaths,
                stats.refinementPaths, stats.reusedPaths, 100. * stats.reusedPaths / stats.gatherPaths);
    if (stats.occupiedCells)
        Println("Cache cells: {} occupied, {} met target, {} black, {} above target at the limit.", stats.occupiedCells,
                stats.cacheConverged, stats.blackCells, stats.CacheLimited());
    if (stats.guidedPaths)
        Println("Guided gather: {} paths after the 64 spp pilot.", stats.guidedPaths);
    if (stats.feedbackPaths)
        Println("Guide feedback: {} paths with an updated guide.", stats.feedbackPaths);
    if (stats.adaptive)
        Println("Adaptive gather: {} converged, {} capped, {} paths (limit {} spp).", stats.converged,
                surfaces.size() - stats.converged, stats.gatherPaths, map.samples);
    Println("Baked {} receivers, {} covered texels at {:.1f} spp in {:.3f} s. Saved {}", map.bindings.size(),
            surfaces.size(), double(stats.gatherPaths) / surfaces.size(), (SDL_GetTicksNS() - start) * 1.e-9,
            path.c_str());
    return !args.params().contains("export") || ExportGltfLightmap(scene, path.c_str(), args, error);
}
