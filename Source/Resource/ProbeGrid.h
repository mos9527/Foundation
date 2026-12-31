#pragma once
#ifdef __cplusplus
inline constexpr
#else
static const
#endif
float kProbeNormalBias = .065f; // Fraction of the finest perpendicular spacing.

#ifdef __cplusplus
#include <cstdint>
inline constexpr
#endif
uint32_t ProbeTileHash(uint32_t x, uint32_t y, uint32_t z)
{
    // Fold high bits down before masking. Regular, widely separated
    // placements can share all the low bits of their tile coordinates.
    uint32_t h = (x * 73856093u) ^ (y * 19349663u) ^ (z * 83492791u);
    return h ^ (h >> 16);
}
