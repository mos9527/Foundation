#pragma once

#ifdef __cplusplus
#include <Math/Math.hpp>
#include <algorithm>
#include <cstdint>
#include <iterator>
using Foundation::Math::float3;
#endif

// Axial distances from the eye (near plane for orthographic views).
struct FroxelGrid
{
    uint32_t width, height, slices;
    float range, startDistance;
    uint32_t cubic;
    float depthScale, depthFactor;
};

enum class RasterFogLights : uint32_t { All, SampleOneLocal, SunOnly };

struct FroxelPush
{
    FroxelGrid grid;
    uint32_t display, slice, slab, lighting; // RasterFogLights or the RealtimePT lighting method.
    uint32_t depthCull;
};

struct FroxelLightingPush
{
    FroxelPush field;
    float historyWeight;
    uint32_t missSamples; // Zero selects a single cell-center sample with no history reads or writes.
    float3 jitter[4];
};

#ifdef __cplusplus
static_assert(sizeof(FroxelGrid) == 32 && sizeof(FroxelPush) == 52 && sizeof(FroxelLightingPush) == 108);

struct FroxelSettings
{
    bool enabled{true};
    uint32_t tileSize{16}, slices{64};
    uint32_t budgetMiB{384};
    float range{48}, startDistance{};
    float depthDistributionScale{32};
    bool temporal{true}, cubic{true}, depthCull{true};
    float historyWeight{.9f};
    uint32_t historyMissSamples{2};
    uint32_t display{}, slice{};
    bool slab{};
    uint32_t lighting{}; // RealtimePT only.
    RasterFogLights rasterLights{RasterFogLights::SampleOneLocal};
    bool probeLighting{true}; // Raster only, when the scene has a baked field.

    static float MaxStart(float range) { return std::min(range - .01f, .999f * range); }
    static float MinDepthScale(uint32_t slices) { return std::max(1.f, slices / 16.f); }
    bool UseHistory() const { return temporal && !slab && historyWeight > 0; }
    RasterFogLights EffectiveRasterLights() const
    {
        // Without accumulation a single local would leave a fixed noise pattern.
        return rasterLights == RasterFogLights::SampleOneLocal && !UseHistory() ? RasterFogLights::All : rasterLights;
    }
    bool UseGather(bool realtime) const { return realtime && !slab && lighting >= 2; }
    bool UseDepthCull() const { return depthCull && !slab; }
    uint32_t FieldCount(bool realtime) const { return !UseHistory() ? 2u : UseGather(realtime) ? 6u : 3u; }
};

inline constexpr char const* kFroxelViews[]{
    "Composite", "XY source", "XZ extinction", "Occupancy", "Optical depth", "Transmittance",
    "Scattering", "Slice index", "Slice thickness", "Invalid values", "Direct", "Indirect + sky",
    "Gather result", "History"
};
inline bool FroxelViewAvailable(FroxelSettings const& grid, bool realtime, uint32_t view)
{
    return view < std::size(kFroxelViews) && (!grid.slab || view < 10) &&
           (view != 12 || grid.UseGather(realtime));
}

inline constexpr char const* kFroxelLighting[]{"All lights + ambient", "Sampled + ambient",
    "Sampled + gather", "Sampled + interleaved gather"};
inline constexpr char const* kRasterFogLights[]{"All lights", "Light sampler", "Sun Only"};
#endif
