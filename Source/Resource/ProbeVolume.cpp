#include "ProbeVolume.hpp"
#include <Core/UUID.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <utility>

namespace
{
    constexpr uint32_t maxProbes = 1u << 20;
    constexpr uint32_t magic = 0x56504146; // FAPV
    enum : uint32_t { HasValidity = 1, HasTransfer = 2, HasSun = 4, HasCellVisibility = 8, HasSharedFaces = 16, HasCoverage = 32 };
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
    static_assert(sizeof(FProbeSH) == 56 && sizeof(FProbeBrick) == 256 && sizeof(FProbeCellVisibility) == 8);
    constexpr size_t maxBytes = 1024ull * 1024 * 1024;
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
        counts[i] = std::isfinite(cells) && cells < maxProbes ? uint32_t(std::max(1.f, cells)) + 1u : 0;
    }
}

uint32_t FProbeGrid::Size() const
{
    if (!ValidAxes())
        return 0;
    uint32_t size = 1;
    for (int i = 0; i < 3; ++i)
    {
        if (!std::isfinite(lower[i]) || !std::isfinite(upper[i]) || !std::isfinite(upper[i] - lower[i]) ||
            upper[i] <= lower[i] || counts[i] < 2 || counts[i] > maxProbes / size)
            return 0;
        size *= counts[i];
    }
    return size;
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

size_t FProbeVolume::StorageBytes() const
{
    return probes.size() * sizeof(FProbeSH) + (coverage.size() + cells.size() + children.size()) * 4 +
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
            uint32_t id = v.cells[linear(nested ? q / 3u : q, dims)];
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
        uint3 p = coord(i, dims);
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
        uint3 p = coarse ? coord(i, dims) : coord(sub % 27, uint3(3));
        uint8_t valid = 0;
        for (uint32_t j = 0; j < 8; ++j)
        {
            uint3 q = p + coord(j, uint3(2));
            uint32_t id = coarse ? linear(q, grid.counts) : v.bricks[sub / 27].index[linear(q, uint3(4))];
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
    const uint32_t base = grid.Size();
    if (!base || n < base || n > maxProbes || StorageBytes() > maxBytes - sizeof(Header) ||
        (bakeOptions & ~(OptionFlagsMask | 0x1fffff00u)) || ((bakeOptions & SecondLevel) && !(bakeOptions & AdaptiveLayout)) ||
        (bakeOptions >> ProbeCapShift) > maxProbes)
        return false;
    if (!coverage.empty())
    {
        uint32_t count = CellCount(grid);
        if (coverage.size() != (count + 31) / 32 || (count % 32 && (coverage.back() >> (count % 32))) ||
            std::ranges::all_of(coverage, [](uint32_t bits) { return bits == 0; }))
            return false;
    }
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
        if (validity.size() != (n + 31) / 32 || cells.size() != CellCount(grid) || parents > cells.size() ||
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
            if (!CellCovered(cell) || i >= parents || std::exchange(used[i], 1)) return false;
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
            if ((header >> 6) != next || !(header & 63u)) return false;
            for (uint32_t sides = header & 63u; sides; sides &= sides - 1)
            {
                if (next + 2 > sharedFaces.size()) return false;
                uint32_t side = std::countr_zero(sides);
                constexpr uint8_t faces[] = {0x55, 0xaa, 0x33, 0xcc, 0x0f, 0xf0};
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
        (v.sharedFaces.empty() ? 0u : HasSharedFaces) | (v.coverage.empty() ? 0u : HasCoverage);
    Header h{magic, FProbeVolume::FormatVersion, v.sourceHash, v.layoutHash, v.grid, uint32_t(v.probes.size()), uint32_t(v.bricks.size()),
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
    put(v.probes);
    put(v.coverage);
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
    if (h.tag != magic || h.version != FProbeVolume::FormatVersion)
        return false;
    const uint32_t base = h.grid.Size();
    if (!base || h.probeCount < base || h.probeCount > maxProbes ||
        (h.flags & ~(HasValidity | HasTransfer | HasSun | HasCellVisibility | HasSharedFaces | HasCoverage)) ||
        ((h.flags & HasSharedFaces) && !(h.flags & HasCellVisibility)) ||
        ((h.flags & HasCellVisibility) && !(h.flags & HasValidity)) || h.childCount > 27u * CellCount(h.grid) ||
        h.brickCount > CellCount(h.grid) + h.childCount)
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
        !take(v.coverage, (h.flags & HasCoverage) ? (CellCount(h.grid) + 31) / 32 : 0) ||
        !take(v.cells, (h.flags & HasValidity) ? CellCount(h.grid) : 0) ||
        !take(v.children, h.childCount) || !take(v.bricks, h.brickCount) || !take(v.brickNeighbors, h.brickCount) ||
        !take(v.validity, (h.flags & HasValidity) ? (h.probeCount + 31) / 32 : 0) ||
        !take(v.cellVisibility, (h.flags & HasCellVisibility) ? CellCount(h.grid) + size_t(h.brickCount) * 27 : 0) ||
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
