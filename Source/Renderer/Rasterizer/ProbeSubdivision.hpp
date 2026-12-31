#pragma once
#include "ProbeBake.hpp"
#include <bit>
#include <tuple>

// Offline union of placement requests. Each base cell owns a first-level
// split bit and 27 possible child splits. No authoring boxes reach the GPU.
namespace ProbeSubdivision
{
    constexpr uint32_t parent = 1u << 27;
    struct Cell
    {
        uint32_t required{}, allowed{};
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
        bool canRefine{};
        FProbeStorage storage{};
        float3 coveredExtent{};

        bool Place(ProbeBakeSettings const& settings, FProbeVolume& v, String& error)
        {
            auto const& grid = v.grid;
            if (!grid.ValidBounds())
            {
                error = "Invalid probe bounds or lattice coordinates.";
                return false;
            }
            coveredExtent = grid.upper - grid.lower;
            const uint3 dims = grid.counts - 1u;
            auto tooLarge = [&]()
            {
                error = "The base grid exceeds the 1 GiB FAPV file limit. Increase spacing or reduce coverage.";
                return false;
            };
            auto fitsBox = [&](uint3 n)
            {
                // Check before multiplying three potentially very distant extents.
                if (uint64_t(n.x + 1) * (n.y + 1) > UINT32_MAX / (n.z + 1)) return false;
                return settings.BaseStorage((n.x + 1) * (n.y + 1) * (n.z + 1), n.x * n.y * n.z).FitsFile();
            };
            if (settings.regions.empty())
            {
                if (!fitsBox(dims) || !v.SetFullCoverage()) return tooLarge();
                return true;
            }

            HashMap<uint3, Cell, FProbeSparseGrid::Hash> occupied(GLOBAL_ALLOC);
            Vector<Pair<uint3, uint3>> bounds(GLOBAL_ALLOC);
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
                bounds.emplace_back(uint3(lo), uint3(hi));
                auto merge = [&](uint3 at, Cell& cell)
                {
                    float3 p(at);
                    if (r.maxLevel >= 1) cell.allowed |= parent;
                    if (r.minLevel >= 1) cell.required |= parent;
                    if (r.maxLevel < 2) return;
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
                };
                // Common fitted box. Generate the same sparse topology directly
                // in canonical order without a transient cell map or sort.
                if (settings.regions.size() == 1 && !box.count && uint3(lo) == uint3(0) && uint3(hi) == dims)
                {
                    if (!fitsBox(dims) || !v.SetFullCoverage()) return tooLarge();
                    cells.resize(v.BaseCellCount());
                    for (uint32_t i = 0; i < cells.size(); ++i) merge(v.BaseCellPosition(i), cells[i]);
                    return true;
                }
                // Reject disjoint cubes before descending into a thin rotated box.
                // Power-of-two scaling preserves the leaf SAT's face convention.
                auto visit = [&](auto&& self, uint3 p, uint32_t side) -> bool
                {
                    if (any(greaterThanEqual(p, uint3(hi))) || any(lessThanEqual(p + side, uint3(lo)))) return true;
                    if (box.count && !box.Touches(float3(p) / float(side), 1.f / float(side))) return true;
                    if (side == 1)
                    {
                        merge(p, occupied[p]);
                        // Distinct cells have distinct lower corners. Stop as soon as even those cannot fit.
                        return settings.BaseStorage(occupied.size(), occupied.size()).FitsFile();
                    }
                    for (uint32_t i = 0; i < 8; ++i)
                        if (!self(self, p + uint3(i & 1, i >> 1 & 1, i >> 2) * (side / 2), side / 2)) return false;
                    return true;
                };
                uint3 span = uint3(hi - lo);
                if (!box.count && !fitsBox(span)) return tooLarge();
                if (!visit(visit, uint3(lo), std::bit_ceil(std::max({span.x, span.y, span.z})))) return tooLarge();
            }
            if (occupied.empty())
            {
                error = "No base cells intersect the probe placements.";
                return false;
            }

            // Size the surface cache using the union of occupied intervals on
            // each axis. Distant placements must not coarsen local lighting.
            for (int a = 0; a < 3; ++a)
            {
                std::sort(bounds.begin(), bounds.end(), [a](auto x, auto y) { return x.first[a] < y.first[a]; });
                uint32_t end = 0, covered = 0;
                for (auto [lo, hi] : bounds)
                {
                    if (hi[a] <= end) continue;
                    covered += hi[a] - std::max(lo[a], end);
                    end = hi[a];
                }
                coveredExtent[a] = grid.Step()[a] * covered;
            }

            Vector<uint3> origins(GLOBAL_ALLOC);
            origins.reserve(occupied.size());
            for (auto const& [p, cell] : occupied) origins.push_back(p);
            std::sort(origins.begin(), origins.end(), [](uint3 a, uint3 b)
                { return std::tie(a.z, a.y, a.x) < std::tie(b.z, b.y, b.x); });
            cells.reserve(origins.size());
            for (auto p : origins) cells.push_back(occupied.at(p));
            occupied.clear();
            v.sparse = FProbeSparseGrid::Build(grid, std::move(origins));
            if (!v.sparse || !settings.BaseStorage(v.BaseCount(), v.BaseCellCount()).FitsFile()) return tooLarge();
            return true;
        }

        bool Measure(ProbeBakeSettings const& settings, FProbeVolume const& v, String& error)
        {
            storage = settings.BaseStorage(v.BaseCount(), v.BaseCellCount());
            if (!settings.adaptive) return true;
            canRefine = cells.empty();
            auto minimum = storage;
            for (auto cell : cells)
            {
                canRefine |= cell.allowed != 0;
                minimum.bricks += std::popcount(cell.required);
                if (settings.subdivisionLevels == 2 && (cell.required & parent)) minimum.children += 27;
            }
            // Half-open brick lattices are disjoint. Only one of their 27 corners is inherited.
            minimum.probes += 26 * minimum.bricks;
            if (!minimum.FitsFile())
            {
                error = "Minimum detail exceeds the 1 GiB FAPV file limit. Reduce coverage or increase spacing.";
                return false;
            }
            return true;
        }
    };
}
