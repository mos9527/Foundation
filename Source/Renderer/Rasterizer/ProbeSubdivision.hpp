#pragma once
#include "ProbeBake.hpp"
#include <bit>

// Offline union of placement requests. Each base cell owns a first-level
// split bit and 27 possible child splits. No authoring boxes reach the GPU.
namespace ProbeSubdivision
{
    constexpr uint32_t parent = 1u << 27;
    struct Cell
    {
        uint32_t required{}, allowed{};
        bool covered{};
    };

    // Separating axes for an affine box (including skewed parents) against
    // world-aligned cells. Face contact alone must not grow the requested area.
    struct Box
    {
        float3 center, lower, upper;
        struct Plane { float3 axis; float box, cell; };
        Array<Plane, 15> planes;
        int count{};

        Box(FProbeGrid const& bounds, FProbeGrid const& grid)
        {
            float3 step = grid.Step();
            if (bounds.axes == mat3(1))
            {
                lower = (bounds.lower - grid.lower) / step;
                upper = (bounds.upper - grid.lower) / step;
                return;
            }
            center = (bounds.axes * ((bounds.lower + bounds.upper) * .5f) - grid.lower) / step;
            float3 halfSize = (bounds.upper - bounds.lower) * .5f;
            mat3 edges;
            for (int i = 0; i < 3; ++i)
                edges[i] = bounds.axes[i] * halfSize[i] / step;
            float3 radius = abs(edges[0]) + abs(edges[1]) + abs(edges[2]);
            lower = center - radius;
            upper = center + radius;
            auto add = [&](float3 axis)
            {
                if (dot(axis, axis) == 0) return;
                float box = abs(dot(axis, edges[0])) + abs(dot(axis, edges[1])) + abs(dot(axis, edges[2]));
                planes[count++] = {axis, box, dot(abs(axis), float3(.5f))};
            };
            for (int i = 0; i < 3; ++i)
            {
                add(mat3(1)[i]);
                add(cross(edges[(i + 1) % 3], edges[(i + 2) % 3]));
                for (int j = 0; j < 3; ++j)
                    add(cross(edges[i], mat3(1)[j]));
            }
        }

        bool Touches(float3 cell, float scale) const
        {
            // Compare integer boundaries directly. Reconstructing a face from
            // a center and a half extent can cross an exact third by one ULP.
            if (!count)
                return all(lessThan(cell, upper * scale)) && all(greaterThan(cell + 1.f, lower * scale));
            float3 delta = cell + .5f - center * scale;
            for (int i = 0; i < count; ++i)
            {
                auto& plane = planes[i];
                if (abs(dot(delta, plane.axis)) >= plane.box * scale + plane.cell)
                    return false;
            }
            return true;
        }
    };

    struct Plan
    {
        Vector<Cell> cells{GLOBAL_ALLOC};
        uint32_t firstCost{}, secondCost{}, secondLimit{~0u};

        bool Build(ProbeBakeSettings const& settings, uint32_t budget, FProbeVolume& v, String& error)
        {
            if (settings.regions.empty()) return true;
            auto& grid = v.grid;
            uint3 dims = grid.counts - 1u;
            cells.resize(dims.x * dims.y * dims.z);
            uint32_t covered = 0;
            for (auto const& r : settings.regions)
            {
                if (grid.axes != mat3(1) || !r.box.ValidAxes() || r.minLevel < 0 || r.minLevel > r.maxLevel ||
                    r.maxLevel > int(settings.adaptive ? settings.subdivisionLevels : 0) ||
                    !all(greaterThan(r.box.upper, r.box.lower)))
                {
                    error = "Invalid probe placement bounds, scene lattice or subdivision range.";
                    return false;
                }
                Box box(r.box, grid);
                float3 lo = clamp(floor(box.lower), float3(0), float3(dims));
                float3 hi = clamp(ceil(box.upper), float3(0), float3(dims));
                if (!all(greaterThan(hi, lo)))
                {
                    error = "A probe placement lies outside the scene lattice.";
                    return false;
                }
                for (uint32_t z = uint32_t(lo.z); z < uint32_t(hi.z); ++z)
                    for (uint32_t y = uint32_t(lo.y); y < uint32_t(hi.y); ++y)
                        for (uint32_t x = uint32_t(lo.x); x < uint32_t(hi.x); ++x)
                        {
                            float3 p(x, y, z);
                            if (!box.Touches(p, 1.f)) continue;
                            auto& cell = cells[x + dims.x * (y + dims.y * z)];
                            if (!cell.covered) ++covered;
                            cell.covered = true;
                            if (r.maxLevel >= 1) cell.allowed |= parent;
                            if (r.minLevel >= 1) cell.required |= parent;
                            if (r.maxLevel < 2) continue;
                            uint32_t mask = 0;
                            if (!box.count && all(lessThanEqual(box.lower, p)) && all(greaterThanEqual(box.upper, p + 1.f)))
                                mask = parent - 1;
                            else
                                for (uint32_t j = 0; j < 27; ++j)
                                {
                                    auto sub = float3(j % 3, j / 3 % 3, j / 9);
                                    if (box.Touches(p * 3.f + sub, 3.f)) mask |= 1u << j;
                                }
                            cell.allowed |= mask;
                            if (r.minLevel == 2) cell.required |= mask;
                        }
            }
            if (!covered)
            {
                error = "No base cells intersect the probe placements.";
                return false;
            }
            if (covered != cells.size())
            {
                v.coverage.resize((cells.size() + 31) / 32, 0u);
                for (uint32_t i = 0; i < cells.size(); ++i)
                    if (cells[i].covered) v.coverage[i / 32] |= 1u << (i % 32);
            }

            // Reserve the exact cost of both floors before ranking any optional
            // bricks. Count each lattice vertex once and omit inherited corners.
            auto cost = [&](uint32_t scale, bool required, uint32_t limit)
            {
                HashSet<uint32_t> added(GLOBAL_ALLOC);
                uint3 fine = dims * (3 * scale) + 1u;
                for (uint32_t i = 0; i < cells.size(); ++i)
                {
                    uint32_t bits = required ? cells[i].required : cells[i].allowed;
                    bits = scale == 1 ? (bits >> 27) : (bits & (parent - 1));
                    if (!bits) continue;
                    uint3 base(i % dims.x, i / dims.x % dims.y, i / (dims.x * dims.y));
                    for (; bits; bits &= bits - 1)
                    {
                        uint32_t j = std::countr_zero(bits);
                        uint3 p = base * scale + uint3(j % 3, j / 3 % 3, j / 9);
                        for (uint32_t k = 0; k < 64; ++k)
                        {
                            uint3 q = p * 3u + uint3(k % 4, k / 4 % 4, k / 16);
                            if (q % 3u == uint3(0)) continue;
                            added.insert(q.x + fine.x * (q.y + fine.y * q.z));
                        }
                        if (added.size() > limit) return limit + 1;
                    }
                }
                return uint32_t(added.size());
            };
            uint32_t extra = budget - grid.Size();
            firstCost = cost(1, true, extra);
            if (firstCost <= extra)
                secondCost = cost(3, true, extra - firstCost);
            if (firstCost + secondCost > extra)
            {
                error = "Required probe subdivisions exceed the scene budget. Raise the cap or lower the minimum level.";
                return false;
            }
            // A small 9x detail box may use only a fraction of the usual
            // half-budget reservation. Release the rest for 3x placement.
            if (settings.subdivisionLevels == 2 && secondCost < extra / 2)
                secondLimit = cost(3, false, extra / 2);
            return true;
        }
    };
}
