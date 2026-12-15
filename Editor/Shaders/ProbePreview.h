#pragma once
#ifdef __cplusplus
#include <Math/Math.hpp>
namespace Editor
{
using Foundation::Math::uint3;
#endif

// A field preview has a square slice above a 4 x 3 directional cross.
static const uint32_t kPreviewSide = 512;
static const uint32_t kCrossHeight = 3 * kPreviewSide / 4;
static const uint32_t kIrradianceSlice = 0, kAtlasSlice = 1, kVisibilitySlice = 2;
struct ProbePreviewPush
{
    uint32_t source, index; // Committed volume row and probe ID, or panorama slot and mip.
    float exposure;
    uint32_t mode;
    uint3 shape;
    uint32_t axis, slice, normal;
    uint32_t coefficient, channel, tileCount, outlines;
    uint32_t cellBase, octants;
#ifdef __cplusplus
    bool operator==(ProbePreviewPush const&) const = default;
#endif
};
#ifdef __cplusplus
static_assert(sizeof(ProbePreviewPush) == 64);
} // namespace Editor
#endif
