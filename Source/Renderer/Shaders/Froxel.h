#pragma once

#ifdef __cplusplus
#include <cstdint>
#endif

// A uniform XY partition of the unjittered view. Z indexes intervals, with
// edge zero at the eye (near plane for an orthographic projection).
struct FroxelGrid
{
    uint32_t width, height, slices;
    float range;
};

struct FroxelPush
{
    FroxelGrid grid;
    uint32_t display, slice, slab, lighting;
};

#ifdef __cplusplus
static_assert(sizeof(FroxelPush) == 32);

struct FroxelSettings
{
    bool enabled{true};
    uint32_t tileSize{16}, slices{64};
    float range{48};
    uint32_t display{}, slice{};
    bool slab{};
    uint32_t lighting{};
    bool probeLighting{true}; // Raster only, when the scene has a baked field.
};

inline constexpr char const* kFroxelViews[]{
    "Composite", "XY source", "XZ extinction", "Occupancy", "Optical depth", "Transmittance",
    "Scattering", "Slice index", "Slice thickness", "Invalid values", "Direct", "Indirect + sky",
    "Gather result", "History"
};
inline constexpr char const* kFroxelLighting[]{"All lights + ambient", "Sampled + ambient",
    "Sampled + gather", "Sampled + interleaved gather"};
#endif
