#define SDL_MAIN_HANDLED
#define FOUNDATION_EXAMPLES_IMPLEMENTATION
#include "Lightmap.hpp"
#include <Asset/LightmapExport.hpp>

bool ExportGltfLightmap(Asset::FImportedScene& scene, const char* path, argh::parser const& args, String& error)
{
    FLightmap map;
    if (!LoadLightmap(path, map))
    {
        error = Format("Missing, invalid or corrupt lightmap {}.", path);
        return false;
    }
    if (map.meshLocal && !Asset::CookLightmapMeshes(scene, Asset::LightmapLayout::Unwrap, error))
        return false;
    if (!Asset::MatchesLightmap(scene, map))
    {
        error = "Lightmap does not match the source scene, material or UV data.";
        return false;
    }
    if (!args.params().contains("export"))
    {
        Println("Verified {}x{} lightmap for {} receivers.", map.size, map.size, map.bindings.size());
        return true;
    }
    uint32_t size = 0;
    float ev = 0;
    if (!(args("output-size", map.size) >> size) || !size || size > FLightmap::MaxSize ||
        !(args("exposure", 0.f) >> ev) || !(std::abs(ev) <= 32))
    {
        error = "Use --output-size=1..4096 and --exposure=-32..32.";
        return false;
    }
    auto& name = args.params().at("export");
    if (!Asset::ExportLightmapSet(name.c_str(), scene, map, size, ev, error))
        return false;
    Println("Exported {} to {}", map.indirectOnly ? "indirect lightmaps" : "lightmaps and Unlit.glb", name.c_str());
    return true;
}
