#pragma once
#include <Resource/Lightmap.hpp>
#include "Scene.hpp"

namespace Asset
{
    // Import order and world transforms must match the committed scene.
    uint64_t LightmapSourceHash(FImportedScene const& scene);
    bool PrepareLightmap(FImportedScene const& scene, bool grid, FLightmap& map, Vector<FLightmapSurface>& surfaces,
                         String& error);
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
