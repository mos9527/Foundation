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

bool BakeGltfLightmap(Asset::FImportedScene const& scene, GPUScene& gpu, ExampleVulkanContext& ctx,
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
    Vector<FLightmapSurface> surfaces(GLOBAL_ALLOC);
    using Layout = Asset::LightmapLayout;
    auto layout = args["unwrap"] ? Layout::Unwrap : args["grid"] ? Layout::Grid : Layout::Auto;
    auto prepare = SDL_GetTicksNS();
    if (!Asset::PrepareLightmap(scene, layout, map, surfaces, error))
        return false;
    auto start = SDL_GetTicksNS();
    Println("Prepared {} layout and rasterized {}x{} in {:.3f} s. Coverage {:.1f}%.",
            !map.cornerUV.empty() ? "xatlas"
                : args["grid"]    ? "UV1 grid"
                                  : "UV1",
            map.size, map.size, (start - prepare) * 1.e-9, 100.0 * surfaces.size() / (map.size * map.size));
    if (!BakeLightmap(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, surfaces, map, error))
        return false;
    Asset::PadLightmap(map, surfaces);
    if (!SaveLightmap(path.c_str(), map))
    {
        error = Format("Cannot write lightmap {}.", path.c_str());
        return false;
    }
    Println("Baked {} receivers, {} covered texels at {} spp in {:.3f} s. Saved {}", map.bindings.size(),
            surfaces.size(), map.samples, (SDL_GetTicksNS() - start) * 1.e-9, path.c_str());
    return !args.params().contains("export") || ExportGltfLightmap(scene, path.c_str(), args, error);
}
