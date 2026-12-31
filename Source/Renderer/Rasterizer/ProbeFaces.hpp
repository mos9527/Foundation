#pragma once
#include "../GPUScene/ProbeVisibility.hpp"

namespace ProbeVisibility
{
    // Insert a zero bit on the face normal. The other two bits index either
    // the four quadrants or the four corners in increasing axis order.
    inline uint32_t LowSide(uint32_t axis, uint32_t q)
    {
        uint32_t lower = (1u << axis) - 1;
        return (q & lower) | ((q & ~lower) << 1);
    }

    inline uint32_t Corner(FProbeVolume const& v, uint32_t cell, uint32_t corner)
    {
        auto c = Unflatten(corner, uint3(2));
        if (cell < v.cells.size())
            return v.BaseCorner(cell, c);
        auto i = cell - uint32_t(v.cells.size());
        return v.bricks[i / 27].index[Linear(Unflatten(i % 27, uint3(3)) + c, uint3(4))];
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
                        auto id = Corner(v, right, c);
                        if (id == Corner(v, left, c | bit) && v.ProbeValid(id)) disputed |= 1u << k;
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

    inline bool PackFaces(FProbeVolume& v, Span<const FaceMasks> flips)
    {
        auto& words = v.sharedFaces;
        words.assign(flips.size(), 0u);
        for (size_t cell = 0; cell < flips.size(); ++cell)
        {
            const auto first = words.size();
            for (uint32_t i = 0; i < 6; ++i)
                if (auto mask = flips[cell][i])
                {
                    // Each header uses the low six bits for side flags.
                    if (first > (UINT32_MAX >> 6)) return false;
                    words[cell] |= (uint32_t(first) << 6) | (1u << i);
                    words.push_back(uint32_t(mask));
                    words.push_back(uint32_t(mask >> 32));
                }
        }
        if (words.size() == flips.size()) words.clear();
        return true;
    }
} // namespace ProbeVisibility
