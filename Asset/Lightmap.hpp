#pragma once
#include <atomic>
#include <functional>
#include <Resource/Lightmap.hpp>
#include "Scene.hpp"

namespace Foundation::Core
{
    class JobSystem;
}

namespace Asset
{
    // Import order and world transforms must match the committed scene.
    uint64_t LightmapSourceHash(FImportedScene const& scene);
    bool MatchesLightmap(FImportedScene const& scene, FLightmap const& map);
    enum class LightmapLayout
    {
        Auto, // Keep authored UV1 if present, otherwise unwrap the scene.
        Grid, // Place each authored UV1 layout in its own tile.
        Unwrap // Cook each receiver once, then place its rectangle per instance.
    };
    // Prepare rigid LOD0 in full precision, before DAG generation and FP16 position quantization.
    // These functions mutate a private bake copy. Repeated calls reuse the existing charts.
    bool CookLightmapMesh(Mesh& mesh, String& error, std::atomic<bool>* cancelled = nullptr);
    bool CookLightmapMeshes(FImportedScene& scene, LightmapLayout layout, String& error,
                            std::atomic<bool>* cancelled = nullptr);
    // One slot per distinct source. Null slots are already cached. The caller participates
    // from outside the worker pool. finish runs concurrently and may update only its own slot.
    bool CookLightmapBatch(Span<Mesh const* const> sources, JobSystem* workers, String& error,
                           std::atomic<bool>* cancelled, std::function<void(size_t, Mesh&&)> const& finish);
    // Optional inspector data. Zero means empty, positive IDs identify xatlas charts
    // (one island per binding for authored UVs). The high bit marks dilated texels.
    constexpr uint32_t LightmapPadding = 1u << 31;
    bool PrepareLightmap(FImportedScene& scene, LightmapLayout layout, FLightmap& map,
                         Vector<FLightmapSurface>& surfaces, String& error, std::atomic<bool>* cancelled = nullptr,
                         Vector<uint32_t>* charts = nullptr);
    void PadLightmap(FLightmap& map, Span<const FLightmapSurface> surfaces, Span<uint32_t> charts = {});
    float3 LightmapDirection(FLightmapSample const& sh);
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
