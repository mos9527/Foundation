#pragma once
#include <atomic>
#include <Resource/Lightmap.hpp>
#include "Scene.hpp"

namespace Asset
{
    // Import order and world transforms must match the committed scene.
    uint64_t LightmapSourceHash(FImportedScene const& scene);
    bool MatchesLightmap(FImportedScene const& scene, FLightmap const& map);
    enum class LightmapLayout
    {
        Auto, // Keep authored UV1 if present, otherwise unwrap the scene.
        Grid, // Place each authored UV1 layout in its own tile.
        Unwrap // Regenerate all receiver UVs.
    };
    bool PrepareLightmap(FImportedScene const& scene, LightmapLayout layout, FLightmap& map,
                         Vector<FLightmapSurface>& surfaces, String& error, std::atomic<bool>* cancelled = nullptr);
    void PadLightmap(FLightmap& map, Span<const FLightmapSurface> surfaces);
    enum class LightmapOutput
    {
        Irradiance,
        Direction,
        Unlit
    };
    // CPU conversion from a completed bake. Does not require an RT-capable device.
    bool ResolveLightmap(FImportedScene const& scene, FLightmap const& map, LightmapOutput target, uint32_t size,
                         Vector<float4>& image, String& error);
} // namespace Asset
