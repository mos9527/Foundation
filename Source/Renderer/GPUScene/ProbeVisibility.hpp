#pragma once
#include <Resource/ProbeVolume.hpp>

Vector<uint32_t> PackProbeVisibility(FProbeVolume const& volume);

// Baked visibility uses the base lattice followed by 27 interpolation cells
// per brick. A cell's integer origin is expressed in units of 1 / scale.
namespace ProbeVisibility
{
    // The bake's receiver guide and runtime shading use the same logical IDs.
    inline void UploadBaseGrid(FProbeVolume const& v, auto& row, auto&& upload)
    {
        row.baseCells = v.BaseCellCount();
        row.baseTiles = v.CoarseTileCount();
        auto& s = *v.sparse;
        row.sparseTiles = upload(s.lookup);
        row.sparseMask = uint32_t(s.lookup.size() - 1);
        row.tileCells = upload(s.tileCells);
        row.coarseBricks = upload(s.tiles);
        row.tilePhase = s.phase.x | (s.phase.y << 2) | (s.phase.z << 4);
    }

    inline uint32_t Linear(uint3 p, uint3 n) { return p.x + n.x * (p.y + n.y * p.z); }
    inline uint3 Unflatten(uint32_t i, uint3 n) { return {i % n.x, i / n.x % n.y, i / (n.x * n.y)}; }

    inline uint32_t CellAt(FProbeVolume const& v, uint3 p, uint32_t scale)
    {
        const uint3 dims = v.grid.counts - 1u;
        if (any(greaterThanEqual(p, dims * scale))) return ~0u;
        uint32_t cell = v.BaseCellAt(p / scale);
        if (cell == ~0u) return ~0u;
        if (scale != 1)
        {
            if (v.cells.empty() || (scale == 9 && v.children.empty())) return ~0u;
            uint32_t brick = v.cells[cell];
            if (scale == 9 && brick != ~0u)
                brick = v.children[27 * brick + Linear(p / 3u % 3u, uint3(3))];
            if (brick == ~0u) return ~0u;
            cell = uint32_t(v.cells.size()) + 27 * brick + Linear(p % 3u, uint3(3));
        }
        return cell;
    }

    inline void ForEachCell(FProbeVolume const& v, auto&& visit)
    {
        const uint32_t base = uint32_t(v.cells.size());
        for (uint32_t i = 0; i < base; ++i)
        {
            auto p = v.BaseCellPosition(i);
            visit(i, p, 1);
            uint32_t brick = v.cells[i];
            if (brick == ~0u) continue;
            for (uint32_t j = 0; j < 27; ++j)
            {
                auto q = 3u * p + Unflatten(j, uint3(3));
                visit(base + 27 * brick + j, q, 3);
                if (v.children.empty()) continue;
                uint32_t child = v.children[27 * brick + j];
                if (child == ~0u) continue;
                for (uint32_t k = 0; k < 27; ++k)
                    visit(base + 27 * child + k, 3u * q + Unflatten(k, uint3(3)), 9);
            }
        }
    }
} // namespace ProbeVisibility
