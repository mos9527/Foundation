#include "ProbeVolume.hpp"
#include <Core/UUID.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <tuple>
#include <utility>

namespace
{
    constexpr uint32_t magic = 0x56504146; // FAPV
    enum : uint32_t { HasValidity = 1, HasTransfer = 2, HasSun = 4, HasCellVisibility = 8, HasSharedFaces = 16 };
    struct Header
    {
        uint32_t tag, version;
        uint64_t sourceHash, layoutHash;
        FProbeGrid grid;
        uint32_t probeCount, brickCount, childCount, flags;
        uint32_t paths, bounces, bakeOptions;
        float3 sunCenter, sunTangent;
        float sunHalfArc;
    };
    static_assert(std::endian::native == std::endian::little);
    static_assert(sizeof(Header) == 152 && sizeof(FProbeGrid) == 72);
    static_assert(sizeof(uint3) == 12 && sizeof(uint4) == 16);
    static_assert(sizeof(FProbeSH) == 56 && sizeof(FProbeBrick) == 256 && sizeof(FProbeCellVisibility) == 8);
    constexpr size_t maxBytes = 1024ull * 1024 * 1024;
    bool ValidBakeOptions(uint32_t options)
    {
        return !(options & ~FProbeVolume::OptionFlagsMask) &&
            (!(options & FProbeVolume::SecondLevel) || (options & FProbeVolume::AdaptiveLayout));
    }

    uint32_t CellCount(FProbeGrid const& g)
    {
        auto n = g.counts - 1u;
        return n.x * n.y * n.z;
    }
    size_t CellValidityWords(FProbeVolume const& v)
    {
        return v.cellVisibility.empty() ? (v.cells.size() + 27 * v.bricks.size() + 3) / 4 : 0;
    }
    bool Finite(float3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
    template <typename T>
    bool ValidHalves(T const& a)
    {
        for (auto v : a)
            if ((v & 0x7c00) == 0x7c00)
                return false;
        return true;
    }
} // namespace

bool FProbeGrid::ValidAxes() const
{
    for (int i = 0; i < 3; ++i)
        if (!Finite(axes[i]) || std::abs(dot(axes[i], axes[i]) - 1.f) > 1e-4f)
            return false;
    return std::abs(determinant(axes)) > 1e-6f;
}

float3 FProbeGrid::FaceDistances() const
{
    auto normals = transpose(inverse(axes));
    return 1.f / float3(length(normals[0]), length(normals[1]), length(normals[2]));
}

Array<float3, 8> FProbeGrid::Corners() const
{
    Array<float3, 8> corners;
    for (int i = 0; i < 8; ++i)
        corners[i] = axes * float3(i & 1 ? upper.x : lower.x, i & 2 ? upper.y : lower.y, i & 4 ? upper.z : lower.z);
    return corners;
}

void FProbeGrid::SetSpacing(float meters)
{
    if (!std::isfinite(meters) || meters <= 0)
    {
        counts = uint3(0);
        return;
    }
    for (int i = 0; i < 3; ++i)
    {
        float intervals = (upper[i] - lower[i]) / meters;
        // Rotation and basis conversion can put an integer extent a few ULPs above a cell boundary.
        float nearest = std::round(intervals);
        if (std::abs(intervals - nearest) <= 4.f * std::numeric_limits<float>::epsilon() * intervals)
            intervals = nearest;
        float cells = std::ceil(intervals);
        counts[i] = std::isfinite(cells) && double(cells) <= MaxIntervals ? uint32_t(std::max(1.f, cells)) + 1u : 0;
    }
}

bool FProbeGrid::ValidBounds() const
{
    if (!ValidAxes()) return false;
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(upper[i] - lower[i]) || upper[i] <= lower[i] || counts[i] < 2 || counts[i] - 1 > MaxIntervals)
            return false;
    return all(greaterThan(Step(), float3(0)));
}

uint32_t FProbeGrid::Size() const
{
    if (!ValidBounds()) return 0;
    uint32_t size = 1;
    for (int i = 0; i < 3; ++i)
    {
        if (counts[i] > UINT32_MAX / size) return 0;
        size *= counts[i];
    }
    return size;
}

SharedPtr<const FProbeSparseGrid> FProbeSparseGrid::Build(FProbeGrid const& grid, Vector<uint3> origins, uint32_t limit)
{
    if (!grid.ValidBounds() || origins.empty() || origins.size() > limit) return {};
    // Each distinct origin contributes at least its own lower corner.
    const uint64_t originBytes = sizeof(uint32_t) + origins.size() * sizeof(uint3);
    if (originBytes > maxBytes - sizeof(Header)) return {};
    const uint64_t remaining = maxBytes - sizeof(Header) - originBytes;
    limit = std::min(limit, uint32_t(remaining / sizeof(FProbeSH)));
    if (origins.size() > limit) return {};
    auto before = [](uint3 a, uint3 b) { return std::tie(a.z, a.y, a.x) < std::tie(b.z, b.y, b.x); };
    auto s = ConstructShared<FProbeSparseGrid>(GLOBAL_ALLOC);
    s->counts = grid.counts;
    s->origins = std::move(origins);
    for (int a = 0; a < 3; ++a)
    {
        double start = double(grid.lower[a]) / grid.Step()[a];
        // Editor lattices are anchored at world zero. A procedural grid may
        // have a fractional origin, in which case align to its own lower face.
        double cell = std::round(start);
        if (std::abs(start - cell) <= 4. * std::numeric_limits<float>::epsilon() * std::max(1., std::abs(start)))
            s->phase[a] = uint32_t((int(std::fmod(cell, 3.)) + 3) % 3);
    }
    HashMap<uint3, uint32_t, Hash> tiles(GLOBAL_ALLOC);
    s->cellTiles.reserve(s->origins.size());
    for (uint32_t i = 0; i < s->origins.size(); ++i)
    {
        uint3 p = s->origins[i];
        if (any(greaterThanEqual(p, grid.counts - 1u))) return {};
        if (i && !before(s->origins[i - 1], p)) return {};
        uint3 q = p + s->phase;
        auto [tile, fresh] = tiles.try_emplace(q / 3u, uint32_t(tiles.size()));
        if (fresh)
        {
            s->tiles.emplace_back().index[0] = ~0u;
            s->tileCells.emplace_back().fill(~0u);
        }
        uint32_t t = tile->second;
        s->cellTiles.push_back(t);
        uint3 local = q % 3u;
        s->tileCells[t][local.x + 3 * local.y + 9 * local.z] = i;
    }

    // Adding a fixed corner preserves the order of the cell origins. Merge
    // eight sorted streams by full coordinates, even across distant tiles.
    Array<uint32_t, 8> next{};
    Array<uint3, 8> front;
    auto corner = [](uint32_t j) { return uint3(j & 1, j >> 1 & 1, j >> 2); };
    for (uint32_t j = 0; j < 8; ++j)
        front[j] = s->origins[0] + corner(j);
    s->vertices.reserve(s->origins.size());
    for (;;)
    {
        const uint3 vertex = *std::min_element(front.begin(), front.end(), before);
        if (vertex.x == ~0u) break;
        uint32_t id = uint32_t(s->vertices.size());
        if (id >= limit) return {};
        s->vertices.push_back(vertex);
        for (uint32_t j = 0; j < 8; ++j)
        {
            if (front[j] != vertex) continue;
            auto& i = next[j];
            auto& indices = s->tiles[s->cellTiles[i]].index;
            if (indices[0] == ~0u) std::fill_n(indices, 64, id); // Pad partial tiles with a local probe.
            uint3 local = (s->origins[i] + s->phase) % 3u + corner(j);
            indices[local.x + 4 * local.y + 16 * local.z] = id;
            ++i;
            front[j] = i < s->origins.size() ? s->origins[i] + corner(j) : uint3(~0u);
        }
    }
    // One entry per occupied tile. The shader probes this immutable table
    // with the same hash, stopping at the first empty slot.
    const uint32_t capacity = std::bit_ceil(2u * uint32_t(tiles.size()));
    s->lookup.assign(capacity, uint4(~0u));
    for (auto const& [p, id] : tiles)
    {
        uint32_t slot = uint32_t(Hash{}(p)) & (capacity - 1);
        while (s->lookup[slot].w != ~0u) slot = (slot + 1) & (capacity - 1);
        s->lookup[slot] = uint4(p, id);
    }
    return s;
}

uint32_t FProbeSparseGrid::Find(uint3 p) const
{
    if (any(greaterThanEqual(p, counts - 1u))) return ~0u;
    uint3 q = p + phase, tile = q / 3u, local = q % 3u;
    const uint32_t mask = uint32_t(lookup.size() - 1);
    uint32_t slot = uint32_t(Hash{}(tile)) & mask;
    while (lookup[slot].w != ~0u)
    {
        if (uint3(lookup[slot]) == tile)
            return tileCells[lookup[slot].w][local.x + 3 * local.y + 9 * local.z];
        slot = (slot + 1) & mask;
    }
    return ~0u;
}

bool FProbeVolume::SetFullCoverage()
{
    sparse.reset();
    const uint32_t vertices = grid.Size();
    if (!vertices || !FProbeStorage{vertices, CellCount(grid)}.FitsFile()) return false;
    const uint3 n = grid.counts - 1u;
    Vector<uint3> origins(GLOBAL_ALLOC);
    origins.reserve(CellCount(grid));
    for (uint32_t z = 0; z < n.z; ++z)
        for (uint32_t y = 0; y < n.y; ++y)
            for (uint32_t x = 0; x < n.x; ++x)
                origins.emplace_back(x, y, z);
    sparse = FProbeSparseGrid::Build(grid, std::move(origins));
    return bool(sparse);
}

float FProbeVolume::ProjectSunAngle(float3 direction) const
{
    float x = dot(direction, sunCenter), y = dot(direction, sunTangent);
    if (AzimuthSun())
    {
        // Signed longitude difference, including a crossing of the panorama seam.
        x = sunCenter.x * direction.x + sunCenter.z * direction.z;
        y = sunCenter.x * direction.z - sunCenter.z * direction.x;
    }
    // Every point is equally close at the pole. Choose the middle instead of amplifying roundoff.
    if (x * x + y * y < 1e-12f)
        return 0.f;
    return clamp(std::atan2(y, x), -sunHalfArc, sunHalfArc);
}

float3 FProbeVolume::SunDirection(float angle) const
{
    float c = std::cos(angle), s = std::sin(angle);
    if (AzimuthSun())
        return {c * sunCenter.x - s * sunCenter.z, sunCenter.y, s * sunCenter.x + c * sunCenter.z};
    return c * sunCenter + s * sunTangent;
}

uint64_t FProbeStorage::PayloadBytes() const
{
    const uint64_t cells = baseCells + 27 * bricks;
    uint64_t bytes = sizeof(uint32_t) + baseCells * sizeof(uint3) + probes * sizeof(FProbeSH) +
        bricks * (sizeof(FProbeBrick) + sizeof(uint32_t)) + (children + sharedFaceWords) * sizeof(uint32_t);
    if (classified)
    {
        bytes += (baseCells + (probes + 31) / 32) * sizeof(uint32_t) + probes * sizeof(float3);
        bytes += octants ? cells * sizeof(FProbeCellVisibility) : ((cells + 3) / 4) * sizeof(uint32_t);
    }
    if (transfer) bytes += probes * sizeof(FProbeTransfer);
    if (sun) bytes += probes * sizeof(FProbeSun);
    return bytes;
}

bool FProbeStorage::FitsFile() const
{
    return PayloadBytes() <= maxBytes - sizeof(Header);
}

size_t FProbeVolume::StorageBytes() const
{
    return (sparse ? sizeof(uint32_t) + sparse->origins.size() * sizeof(uint3) : 0) +
        probes.size() * sizeof(FProbeSH) + (cells.size() + children.size()) * 4 +
        bricks.size() * sizeof(FProbeBrick) + (brickNeighbors.size() + validity.size()) * sizeof(uint32_t) +
        cellVisibility.size() * sizeof(FProbeCellVisibility) + (cellValidity.size() + sharedFaces.size()) * sizeof(uint32_t) +
        samplePositions.size() * sizeof(float3) + transfer.size() * sizeof(FProbeTransfer) + sun.size() * sizeof(FProbeSun);
}

bool FProbeVolume::FinalizeSampling()
{
    brickNeighbors.assign(bricks.size(), 0u);
    cellValidity.assign(CellValidityWords(*this), 0u);
    if (!Valid())
        return false;
    if (cells.empty())
        return true;

    const auto& v = std::as_const(*this);
    const uint3 dims = grid.counts - 1u;
    auto linear = [](uint3 p, uint3 n) { return p.x + n.x * (p.y + n.y * p.z); };
    auto coord = [](uint32_t i, uint3 n) { return uint3(i % n.x, i / n.x % n.y, i / (n.x * n.y)); };

    // An outer face never fades. A child across a parent boundary can be missing
    // either because its parent is coarse or because that parent has no such child.
    auto neighbors = [&](uint3 p, bool nested)
    {
        uint32_t mask = 0;
        const uint3 bounds = nested ? 3u * dims : dims;
        for (uint32_t i = 0; i < 27; ++i)
        {
            uint3 q = p + coord(i, uint3(3)) - 1u;
            if (any(greaterThanEqual(q, bounds))) continue;
            uint32_t cell = BaseCellAt(nested ? q / 3u : q);
            uint32_t id = cell == ~0u ? ~0u : v.cells[cell];
            if (nested && id != ~0u)
                id = v.children[27 * id + linear(q % 3u, uint3(3))];
            if (id == ~0u) mask |= 1u << i;
        }
        return mask;
    };
    for (uint32_t i = 0; i < cells.size(); ++i)
    {
        uint32_t parent = v.cells[i];
        if (parent == ~0u) continue;
        uint3 p = BaseCellPosition(i);
        brickNeighbors[parent] = neighbors(p, false);
        if (children.empty()) continue;
        for (uint32_t j = 0; j < 27; ++j)
        {
            uint32_t child = v.children[27 * parent + j];
            if (child != ~0u)
                brickNeighbors[child] = neighbors(3u * p + coord(j, uint3(3)), true);
        }
    }

    for (uint32_t i = 0; i < cells.size() + 27 * bricks.size(); ++i)
    {
        const bool coarse = i < cells.size();
        const uint32_t sub = coarse ? 0 : i - uint32_t(cells.size());
        uint3 p = coord(sub % 27, uint3(3));
        uint8_t valid = 0;
        for (uint32_t j = 0; j < 8; ++j)
        {
            uint3 corner = coord(j, uint3(2));
            uint32_t id = coarse ? BaseCorner(i, corner) : v.bricks[sub / 27].index[linear(p + corner, uint3(4))];
            if (ProbeValid(id)) valid |= uint8_t(1u << j);
        }
        if (cellVisibility.empty())
            cellValidity[i / 4] |= uint32_t(valid) << (8 * (i % 4));
        else
            for (auto& octant : cellVisibility[i])
                octant &= valid;
    }
    return true;
}

bool FProbeVolume::Valid() const
{
    size_t n = probes.size();
    const uint32_t base = BaseCount();
    if (!sparse || !grid.ValidBounds() || sparse->counts != grid.counts) return false;
    if (!base || n < base || StorageBytes() > maxBytes - sizeof(Header) ||
        !ValidBakeOptions(bakeOptions))
        return false;
    if (brickNeighbors.size() != bricks.size() || cellValidity.size() != CellValidityWords(*this))
        return false;
    if (samplePositions.size() != (validity.empty() ? 0 : n))
        return false;
    for (auto p : samplePositions)
        if (!Finite(p)) return false;
    for (auto mask : brickNeighbors)
        if (mask >> 27 || (mask & (1u << 13)))
            return false;
    if (validity.empty())
    {
        if (n != base || !cells.empty() || !children.empty() || !bricks.empty() || !cellVisibility.empty())
            return false;
    }
    else
    {
        size_t parents = children.empty() ? bricks.size() : children.size() / 27;
        if (validity.size() != (n + 31) / 32 || cells.size() != BaseCellCount() || parents > cells.size() ||
            parents > bricks.size() || bricks.size() - parents > children.size() || children.size() % 27 ||
            (!cellVisibility.empty() && cellVisibility.size() != cells.size() + 27 * bricks.size()) ||
            (!children.empty() && !(bakeOptions & SecondLevel)))
            return false;
        // A brick's neighborhood belongs to exactly one lattice location.
        Vector<uint8_t> used(bricks.size(), 0, GLOBAL_ALLOC);
        size_t assigned = 0;
        for (uint32_t cell = 0; cell < cells.size(); ++cell)
        {
            auto i = cells[cell];
            if (i == ~0u) continue;
            if (i >= parents || std::exchange(used[i], 1)) return false;
            ++assigned;
        }
        for (auto i : children)
        {
            if (i == ~0u) continue;
            if (i < parents || i >= bricks.size() || std::exchange(used[i], 1)) return false;
            ++assigned;
        }
        if (assigned != bricks.size()) return false;
        for (auto& b : bricks)
            for (auto i : b.index)
                if (i >= n)
                    return false;
        if (n % 32 && (validity.back() >> (n % 32)))
            return false;
    }
    if (!sharedFaces.empty())
    {
        // The shader walks the side bits in ascending order. Validate every
        // address and disallow a flip outside the four facing taps/corners.
        size_t next = cellVisibility.size();
        if (!next || sharedFaces.size() < next) return false;
        for (size_t i = 0; i < cellVisibility.size(); ++i)
        {
            uint32_t header = sharedFaces[i];
            if (!header) continue;
            if ((header >> 6) != next) return false;
            constexpr uint8_t faces[] = {0x55, 0xaa, 0x33, 0xcc, 0x0f, 0xf0};
            if (!(header & 63u))
            {
                if (next + 3 > sharedFaces.size()) return false;
                header = sharedFaces[next++];
                uint32_t mask = (header >> 6) & 255u, side = header >> 14;
                if (!mask || side >= 6 || (mask & ~faces[side])) return false;
                for (uint32_t bits = mask; bits; bits &= bits - 1)
                    if (!ProbeValid(CellCorner(uint32_t(i), std::countr_zero(bits)))) return false;
                next += 2; // All oct10:10 / UNORM12 plane encodings are finite.
            }
            for (uint32_t sides = header & 63u; sides; sides &= sides - 1)
            {
                if (next + 2 > sharedFaces.size()) return false;
                uint32_t side = std::countr_zero(sides);
                uint64_t mask = sharedFaces[next] | (uint64_t(sharedFaces[next + 1]) << 32);
                if (!mask) return false;
                for (uint32_t tap = 0; tap < 8; ++tap)
                {
                    uint32_t allowed = (faces[side] & (1u << tap)) ? faces[side] : 0u;
                    if (uint8_t(mask >> (8 * tap)) & ~allowed) return false;
                }
                next += 2;
            }
        }
        if (next != sharedFaces.size()) return false;
    }
    for (auto& p : probes)
        if (p.rgb[27] || !ValidHalves(p.rgb))
            return false;
    if (!transfer.empty() && transfer.size() != n)
        return false;
    for (auto& t : transfer)
    {
        if (!ValidHalves(t.sky))
            return false;
        for (auto& col : t.bounce)
            if (!ValidHalves(col))
                return false;
    }
    if (AzimuthSun() && (sun.empty() || length(float2(sunCenter.x, sunCenter.z)) < .001f))
        return false;
    if (!sun.empty())
    {
        if (transfer.empty() || sun.size() != n || !(sunHalfArc > 0 && sunHalfArc < pi<float>()) ||
            !Finite(sunCenter) || !Finite(sunTangent) || std::abs(length(sunCenter) - 1) > 1e-4f ||
            std::abs(length(sunTangent) - 1) > 1e-4f || std::abs(dot(sunCenter, sunTangent)) > 1e-4f)
            return false;
        for (auto& t : sun)
            for (auto& col : t.response)
                if (!ValidHalves(col))
                    return false;
    }
    return true;
}

bool EncodeProbeVolume(FProbeVolume const& v, Vector<unsigned char>& bytes)
{
    if (!v.Valid())
        return false;
    uint32_t flags = (v.validity.empty() ? 0u : HasValidity) | (v.transfer.empty() ? 0u : HasTransfer) |
        (v.sun.empty() ? 0u : HasSun) | (v.cellVisibility.empty() ? 0u : HasCellVisibility) |
        (v.sharedFaces.empty() ? 0u : HasSharedFaces);
    Header h{magic, FProbeVolume::FormatVersion,
             v.sourceHash, v.layoutHash, v.grid, uint32_t(v.probes.size()), uint32_t(v.bricks.size()),
             uint32_t(v.children.size()), flags, v.paths, v.bounces, v.bakeOptions, v.sunCenter, v.sunTangent,
             v.sunHalfArc};
    bytes.resize(sizeof(h) + v.StorageBytes());
    auto* dst = bytes.data() + sizeof(h);
    auto put = [&](auto const& a)
    {
        if (a.empty())
            return;
        size_t size = a.size() * sizeof(a[0]);
        std::memcpy(dst, a.data(), size);
        dst += size;
    };
    uint32_t count = v.BaseCellCount();
    std::memcpy(dst, &count, sizeof(count));
    dst += sizeof(count);
    put(v.sparse->origins);
    put(v.probes);
    put(v.cells);
    put(v.children);
    put(v.bricks);
    put(v.brickNeighbors);
    put(v.validity);
    put(v.cellVisibility);
    put(v.cellValidity);
    put(v.samplePositions);
    put(v.transfer);
    put(v.sun);
    put(v.sharedFaces);
    std::memcpy(bytes.data(), &h, sizeof(h));
    return true;
}

bool DecodeProbeVolume(Span<const unsigned char> bytes, FProbeVolume& volume, AssetBytes backing)
{
    Header h{};
    if (bytes.size() < sizeof(h) || bytes.size() > maxBytes)
        return false;
    std::memcpy(&h, bytes.data(), sizeof(h));
    if (h.tag != magic || h.version != FProbeVolume::FormatVersion || !ValidBakeOptions(h.bakeOptions) ||
        !h.grid.ValidBounds() || !h.probeCount ||
        (h.flags & ~(HasValidity | HasTransfer | HasSun | HasCellVisibility | HasSharedFaces)) ||
        ((h.flags & HasSharedFaces) && !(h.flags & HasCellVisibility)) ||
        ((h.flags & HasCellVisibility) && !(h.flags & HasValidity)))
        return false;
    FProbeVolume v;
    v.grid = h.grid;
    v.sourceHash = h.sourceHash;
    v.layoutHash = h.layoutHash;
    v.paths = h.paths;
    v.bounces = h.bounces;
    v.bakeOptions = h.bakeOptions;
    v.sunCenter = h.sunCenter;
    v.sunTangent = h.sunTangent;
    v.sunHalfArc = h.sunHalfArc;
    size_t offset = sizeof(h);
    {
        if (bytes.size() - offset < 4) return false;
        uint32_t count;
        std::memcpy(&count, bytes.data() + offset, 4);
        offset += 4;
        const FProbeStorage layout{.probes = h.probeCount, .baseCells = count, .bricks = h.brickCount,
            .children = h.childCount, .classified = bool(h.flags & HasValidity),
            .octants = bool(h.flags & HasCellVisibility), .transfer = bool(h.flags & HasTransfer),
            .sun = bool(h.flags & HasSun)};
        if (!count || count > h.probeCount || h.childCount > 27ull * count || h.brickCount > uint64_t(count) + h.childCount ||
            layout.PayloadBytes() > bytes.size() - sizeof(h)) return false;
        Vector<uint3> origins(count, GLOBAL_ALLOC);
        std::memcpy(origins.data(), bytes.data() + offset, count * sizeof(uint3));
        offset += count * sizeof(uint3);
        v.sparse = FProbeSparseGrid::Build(v.grid, std::move(origins), h.probeCount);
        if (!v.sparse) return false;
    }
    const uint32_t cells = v.BaseCellCount();
    auto take = [&](auto& a, size_t n)
    {
        if (n > (bytes.size() - offset) / sizeof(a[0]))
            return false;
        if (n)
        {
            if (backing)
                a.Borrow(backing.Slice(offset, n * sizeof(a[0])));
            else
            {
                a.resize(n);
                std::memcpy(a.data(), bytes.data() + offset, n * sizeof(a[0]));
            }
            offset += n * sizeof(a[0]);
        }
        return true;
    };
    if (!take(v.probes, h.probeCount) ||
        !take(v.cells, (h.flags & HasValidity) ? cells : 0) ||
        !take(v.children, h.childCount) || !take(v.bricks, h.brickCount) || !take(v.brickNeighbors, h.brickCount) ||
        !take(v.validity, (h.flags & HasValidity) ? (h.probeCount + 31) / 32 : 0) ||
        !take(v.cellVisibility, (h.flags & HasCellVisibility) ? cells + size_t(h.brickCount) * 27 : 0) ||
        !take(v.cellValidity, CellValidityWords(v)) ||
        !take(v.samplePositions, (h.flags & HasValidity) ? h.probeCount : 0) ||
        !take(v.transfer, (h.flags & HasTransfer) ? h.probeCount : 0) ||
        !take(v.sun, (h.flags & HasSun) ? h.probeCount : 0))
        return false;
    if (h.flags & HasSharedFaces)
    {
        size_t count = (bytes.size() - offset) / sizeof(uint32_t);
        if (count < v.cellVisibility.size() || count > v.cellVisibility.size() * FProbeVolume::MaxFaceWordsPerCell ||
            !take(v.sharedFaces, count))
            return false;
    }
    if (offset != bytes.size() || !v.Valid())
        return false;
    volume = std::move(v);
    return true;
}

bool LoadProbeVolume(const char* path, FProbeVolume& volume)
{
    if (!path || !*path)
        return false;
    auto file = AssetBytes::Open(path);
    return file && DecodeProbeVolume(file.Bytes(), volume, file);
}

bool SaveProbeVolume(const char* path, FProbeVolume const& volume)
{
    Vector<unsigned char> bytes(GLOBAL_ALLOC);
    if (!path || !*path || !EncodeProbeVolume(volume, bytes))
        return false;
    namespace fs = std::filesystem;
    auto target = fs::u8path(path);
    char uuid[40];
    auto temp = target;
    temp += ".";
    temp += FUUID::Generate().Format(uuid, sizeof(uuid));
    temp += ".tmp";
    std::ofstream file(temp, std::ios::binary);
    if (!file)
        return false;
    file.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    file.close();
    std::error_code ec;
    if (file.good())
    {
        auto name = temp.u8string();
        ec = Foundation::Platform::ReplaceFileGeneration({reinterpret_cast<const char*>(name.data()), name.size()}, path);
        if (!ec)
            return true;
    }
    fs::remove(temp, ec);
    return false;
}
