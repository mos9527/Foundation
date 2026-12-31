#pragma once
#include "../GPUScene/ProbeVisibility.hpp"
#include <Resource/Mesh.hpp>
#include <bit>

namespace ProbeVisibility
{
    // Insert a zero bit on the face normal. The other two bits index either
    // the four quadrants or the four corners in increasing axis order.
    inline uint32_t LowSide(uint32_t axis, uint32_t q)
    {
        uint32_t lower = (1u << axis) - 1;
        return (q & lower) | ((q & ~lower) << 1);
    }

    struct FaceQuery
    {
        float3 center;
        uint32_t left, right;
        uint8_t axis, tap, disputed, scale;
    };

    inline Vector<FaceQuery> FindDisputes(FProbeVolume const& v)
    {
        Vector<FaceQuery> queries(GLOBAL_ALLOC);
        auto visit = [&](uint32_t left, uint3 p, uint32_t scale)
        {
            const float3 step = v.grid.Step() / float(scale);
            for (uint32_t a = 0; a < 3; ++a)
            {
                // Visit each same-level face once, including neighbors in other bricks.
                auto next = p;
                ++next[a];
                const uint32_t right = CellAt(v, next, scale);
                if (right == ~0u) continue;
                uint32_t bit = 1u << a;
                constexpr uint32_t low[] = {0x55, 0x33, 0x0f};
                for (uint32_t q = 0; q < 4; ++q)
                {
                    uint32_t tap = LowSide(a, q);
                    uint32_t diff = (v.cellVisibility[left][tap | bit] >> bit) ^ v.cellVisibility[right][tap];
                    if (!(diff & low[a])) continue;
                    uint32_t disputed = 0;
                    for (uint32_t k = 0; k < 4; ++k)
                    {
                        uint32_t c = LowSide(a, k);
                        if (!(diff & (1u << c))) continue;
                        auto id = v.CellCorner(right, c);
                        if (id == v.CellCorner(left, c | bit) && v.ProbeValid(id)) disputed |= 1u << k;
                    }
                    if (!disputed) continue;
                    float3 point = float3(p) + .25f + .5f * float3(Unflatten(tap, uint3(2)));
                    point[a] = float(next[a]);
                    queries.push_back({v.grid.axes * (v.grid.lower + point * step), left, right,
                                       uint8_t(a), uint8_t(tap), uint8_t(disputed), uint8_t(scale)});
                }
            }
        };
        ForEachCell(v, visit);
        return queries;
    }

    // Only the side that disagrees with the ray needs a change. Keep octant
    // byte order so shading can reuse the receiver-plane filter.
    using FaceMasks = Array<uint64_t, 6>;
    inline void ResolveFace(FProbeVolume const& v, FaceQuery const& q, uint32_t answer, Span<FaceMasks> flips)
    {
        if (answer == 16) return;
        uint32_t bit = 1u << q.axis;
        for (uint32_t k = 0; k < 4; ++k)
        {
            if (!(q.disputed & (1u << k))) continue;
            uint32_t c = LowSide(q.axis, k);
            bool visible = (answer & (1u << k)) != 0;
            if (bool(v.cellVisibility[q.right][q.tap] & (1u << c)) != visible)
                flips[q.right][2 * q.axis] |= 1ull << (8 * q.tap + c);
            else
                flips[q.left][2 * q.axis + 1] |= 1ull << (8 * (q.tap | bit) + (c | bit));
        }
    }

    // Two agreeing octants can both lie on the wrong side of a wall. Survey
    // actual receivers near valid corners that none of this cell's taps see.
    struct SurfaceQuery
    {
        uint3 origin;
        uint32_t cell;
        uint8_t scale, valid, missed, sides;
    };

    inline Vector<SurfaceQuery> FindSurfaces(FProbeVolume const& v)
    {
        Vector<SurfaceQuery> queries(GLOBAL_ALLOC);
        ForEachCell(v, [&](uint32_t cell, uint3 p, uint32_t scale)
        {
            uint32_t seen = 0, valid = 0, sides = 0;
            for (uint8_t mask : v.cellVisibility[cell]) seen |= mask;
            if (seen == 255) return;
            for (uint32_t c = 0; c < 8; ++c)
                if (v.ProbeValid(v.CellCorner(cell, c))) valid |= 1u << c;
            uint32_t missed = valid & ~seen;
            if (!missed) return;
            for (uint32_t side = 0; side < 6; ++side)
            {
                uint32_t axis = side / 2, bit = 1u << axis;
                uint3 q = p;
                q[axis] += (side & 1) ? 1u : ~0u;
                uint32_t adjacent = CellAt(v, q, scale);
                if (adjacent == ~0u) continue;
                uint32_t shared = 0;
                for (uint32_t k = 0; k < 4; ++k)
                {
                    uint32_t c = LowSide(axis, k) | ((side & 1) << axis);
                    if (v.CellCorner(cell, c) == v.CellCorner(adjacent, c ^ bit)) shared |= 1u << c;
                }
                if (std::popcount(shared) == 4 && (shared & missed)) sides |= 1u << side;
            }
            if (sides) queries.push_back({p, cell, uint8_t(scale), uint8_t(valid), uint8_t(missed), uint8_t(sides)});
        });
        return queries;
    }

    struct SurfaceMasks
    {
        uint32_t entry{}, planes[2]{};
    };

    // Fit at most two oriented planes (e.g. wall and roof). Reject a plane if
    // any of its samples disagree on visibility or have no common shared face.
    inline SurfaceMasks ResolveSurfaces(Span<const float4> samples)
    {
        struct Plane
        {
            float3 normal;
            float distance;
            uint32_t mask, sides, votes;

            // In a unit cell centered at zero, the last octant center
            // projects to |n|_1 / 4. The nearest corner of a positive face
            // projects to n[axis] - |n|_1 / 2 (negate n[axis] for negative).
            // Only replace the octants if a surface separates all eight
            // centers from all four corners of this face.
            uint32_t SeparatedFaces() const
            {
                float span = dot(abs(normal), float3(1));
                if (distance <= .25f * span) return 0;
                for (uint32_t a = 0; a < 3; ++a)
                    if (std::abs(normal[a]) > distance + .5f * span)
                        return sides & (1u << (2 * a + uint32_t(normal[a] > 0)));
                return 0;
            }

            uint32_t FrontCorners() const
            {
                uint32_t corners = 0;
                for (uint32_t c = 0; c < 8; ++c)
                {
                    float3 p = float3(Unflatten(c, uint3(2))) - .5f;
                    if (dot(normal, p) > distance) corners |= 1u << c;
                }
                return corners;
            }
        };
        Plane planes[64];
        if (samples.size() > std::size(planes)) return {};
        uint32_t count = 0;
        for (auto hit : samples)
        {
            if (!hit.w) continue;
            auto normal = UnpackUnitOctahedralSnorm(float2(hit));
            uint32_t bits = uint32_t(hit.w), mask = bits & 255u, sides = (bits >> 8) & 63u;
            uint32_t i = 0;
            for (; i < count; ++i)
                if (dot(planes[i].normal, normal) > .99995f && std::abs(planes[i].distance - hit.z) < .004f)
                    break;
            if (i == count) planes[count++] = {normal, hit.z, mask, sides, 0};
            auto& plane = planes[i];
            plane.sides &= mask == plane.mask ? sides : 0u;
            ++plane.votes;
        }
        SurfaceMasks result{};
        for (uint32_t i = 0; i < count; ++i)
        {
            auto const& plane = planes[i];
            if (!plane.sides || !plane.mask || plane.votes < 2 || std::popcount(plane.mask) == 4) continue;
            auto side = plane.SeparatedFaces();
            if (!side) continue;
            // A second surface must independently confirm the same mask.
            // Reject visibility changes that the two planes cannot explain.
            for (uint32_t j = 0; j < count; ++j)
            {
                auto const& other = planes[j];
                if (i == j || other.mask != plane.mask || other.votes < 2 || !(side & other.sides) ||
                    std::abs(dot(plane.normal, other.normal)) >= .999f) continue;
                if ((plane.FrontCorners() & other.FrontCorners()) != plane.mask) continue;
                if (result.entry) return {}; // More than one fit.
                auto encode = [](Plane const& p)
                {
                    float2 oct = PackUnitOctahedralSnorm(p.normal);
                    uint2 xy = uint2(round(clamp(oct * .5f + .5f, 0.f, 1.f) * 1023.f));
                    uint32_t d = uint32_t(round(clamp(p.distance * .5f + .5f, 0.f, 1.f) * 4095.f));
                    return xy.x | (xy.y << 10) | (d << 20);
                };
                auto entry = plane.mask | (uint32_t(std::countr_zero(side)) << 8);
                result = {entry, {encode(plane), encode(other)}};
            }
        }
        return result;
    }

    inline bool PackFaces(FProbeVolume& v, Span<const FaceMasks> flips, Span<const SurfaceMasks> surfaces = {})
    {
        if (!surfaces.empty() && surfaces.size() != flips.size()) return false;
        auto& words = v.sharedFaces;
        words.assign(flips.size(), 0u);
        for (size_t cell = 0; cell < flips.size(); ++cell)
        {
            const auto first = words.size();
            uint32_t sides = 0;
            for (uint32_t i = 0; i < 6; ++i)
                if (flips[cell][i]) sides |= 1u << i;
            uint32_t entry = surfaces.empty() ? 0 : surfaces[cell].entry;
            if (!sides && !entry) continue;
            if (first > (UINT32_MAX >> 6)) return false;
            words[cell] = (uint32_t(first) << 6) | (entry ? 0u : sides);
            if (entry)
            {
                words.push_back(sides | (entry << 6));
                words.push_back(surfaces[cell].planes[0]);
                words.push_back(surfaces[cell].planes[1]);
            }
            for (uint32_t i = 0; i < 6; ++i)
                if (auto mask = flips[cell][i])
                {
                    words.push_back(uint32_t(mask));
                    words.push_back(uint32_t(mask >> 32));
                }
        }
        if (words.size() == flips.size()) words.clear();
        return true;
    }
} // namespace ProbeVisibility
