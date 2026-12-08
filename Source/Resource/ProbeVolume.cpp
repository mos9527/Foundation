#include "ProbeVolume.hpp"
#include <Core/UUID.hpp>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace
{
    constexpr uint32_t maxProbes = 1u << 20;
    constexpr uint32_t magic = 0x56504146; // FAPV
    struct Header
    {
        uint32_t tag, version, count;
        FProbeGrid grid;
        uint64_t checksum;
    };
    static_assert(std::endian::native == std::endian::little);
    static_assert(sizeof(Header) == 56 && offsetof(Header, checksum) == 48 && sizeof(FProbeSH) == 56);
    struct Extension
    {
        uint64_t sourceHash;
        uint32_t flags, brickCount, paths, bounces;
        float3 center, tangent;
        float halfArc;
        uint32_t options;
    };
    static_assert(sizeof(Extension) == 56 && sizeof(FProbeVisibility) == 272 && sizeof(FProbeBrick) == 256);
    constexpr size_t maxBytes = 1024ull * 1024 * 1024;
    uint64_t Checksum(Header const& h, Span<const unsigned char> bytes)
    {
        auto hash = FNV1a64CombineBytes(kFNV1a64OffsetBasis, &h, offsetof(Header, checksum));
        return FNV1a64CombineBytes(hash, bytes.data() + sizeof(h), bytes.size() - sizeof(h));
    }
    uint32_t CellCount(FProbeGrid const& g)
    {
        auto n = g.counts - 1u;
        return n.x * n.y * n.z;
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

void FProbeGrid::SetSpacing(float meters)
{
    if (!std::isfinite(meters) || meters <= 0)
    {
        counts = uint3(0);
        return;
    }
    for (int i = 0; i < 3; ++i)
    {
        float count = std::ceil((upper[i] - lower[i]) / meters);
        counts[i] = std::isfinite(count) && count <= maxProbes ? uint32_t(std::max(2.f, count)) : 0;
    }
}

uint32_t FProbeGrid::Size() const
{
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
    // Every point is equally close at the pole. Choose the middle instead of amplifying roundoff.
    if (x * x + y * y < 1e-12f)
        return 0.f;
    return clamp(std::atan2(y, x), -sunHalfArc, sunHalfArc);
}

float3 FProbeVolume::SunDirection(float angle) const
{
    return std::cos(angle) * sunCenter + std::sin(angle) * sunTangent;
}

size_t FProbeVolume::StorageBytes() const
{
    return probes.size() * sizeof(FProbeSH) + (cells.size() + children.size()) * 4 +
        bricks.size() * sizeof(FProbeBrick) + visibility.size() * sizeof(FProbeVisibility) +
        transfer.size() * sizeof(FProbeTransfer) + sun.size() * sizeof(FProbeSun);
}

bool FProbeVolume::Valid() const
{
    size_t n = probes.size();
    if (!grid.Size() || n < grid.Size() || n > maxProbes ||
        StorageBytes() > maxBytes - sizeof(Header) - sizeof(Extension))
        return false;
    if (visibility.empty())
    {
        if (n != grid.Size() || !cells.empty() || !children.empty() || !bricks.empty())
            return false;
    }
    else
    {
        size_t parents = children.empty() ? bricks.size() : children.size() / 27;
        if (visibility.size() != n || cells.size() != CellCount(grid) || parents > cells.size() ||
            parents > bricks.size() || bricks.size() - parents > children.size() || children.size() % 27 ||
            (!children.empty() && !(bakeOptions & 8u)))
            return false;
        for (auto i : cells)
            if (i != ~0u && i >= parents)
                return false;
        for (auto i : children)
            if (i != ~0u && (i < parents || i >= bricks.size()))
                return false;
        for (auto& b : bricks)
            for (auto i : b.index)
                if (i >= n)
                    return false;
        for (auto& v : visibility)
            if (!Finite(v.offset) || !std::isfinite(v.range) || v.range < 0 ||
                any(greaterThan(abs(v.offset), grid.upper - grid.lower)))
                return false;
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
    Header h{magic, (v.bakeOptions & 8u) ? 3u : 2u, uint32_t(v.probes.size()), v.grid, 0};
    Extension x{v.sourceHash,
                (!v.visibility.empty() ? 1u : 0u) | (!v.transfer.empty() ? 2u : 0u) | (!v.sun.empty() ? 4u : 0u),
                uint32_t(v.bricks.size()),
                v.paths,
                v.bounces,
                v.sunCenter,
                v.sunTangent,
                v.sunHalfArc,
                v.bakeOptions};
    bytes.resize(sizeof(h) + sizeof(x) + v.StorageBytes());
    auto* dst = bytes.data() + sizeof(h);
    std::memcpy(dst, &x, sizeof(x));
    dst += sizeof(x);
    auto put = [&](auto const& a)
    {
        if (a.empty())
            return;
        size_t size = a.size() * sizeof(a[0]);
        std::memcpy(dst, a.data(), size);
        dst += size;
    };
    put(v.probes);
    put(v.cells);
    put(v.bricks);
    put(v.visibility);
    put(v.transfer);
    put(v.sun);
    put(v.children);
    h.checksum = Checksum(h, bytes);
    std::memcpy(bytes.data(), &h, sizeof(h));
    return true;
}

bool DecodeProbeVolume(Span<const unsigned char> bytes, FProbeVolume& volume)
{
    Header h{};
    if (bytes.size() < sizeof(h) || bytes.size() > maxBytes)
        return false;
    std::memcpy(&h, bytes.data(), sizeof(h));
    if (h.tag != magic || (h.version < 1 || h.version > 3) || !h.grid.Size() || h.count < h.grid.Size() ||
        h.count > maxProbes || h.checksum != Checksum(h, bytes))
        return false;
    FProbeVolume v;
    v.grid = h.grid;
    size_t offset = sizeof(h);
    Extension x{};
    if (h.version >= 2)
    {
        if (bytes.size() - offset < sizeof(x))
            return false;
        std::memcpy(&x, bytes.data() + offset, sizeof(x));
        offset += sizeof(x);
        if ((x.flags & ~7u) || (x.options & 0xe00000f0u) || (x.options >> 8) > maxProbes ||
            bool(x.options & 8u) != (h.version == 3) || x.brickCount > CellCount(h.grid) * (h.version == 3 ? 28u : 1u))
            return false;
        v.sunCenter = x.center;
        v.sunTangent = x.tangent;
        v.sunHalfArc = x.halfArc;
        v.bakeOptions = x.options;
        v.sourceHash = x.sourceHash;
        v.paths = x.paths;
        v.bounces = x.bounces;
    }
    auto take = [&](auto& a, size_t n)
    {
        if (n > (bytes.size() - offset) / sizeof(a[0]))
            return false;
        if (n)
        {
            a.resize(n);
            std::memcpy(a.data(), bytes.data() + offset, n * sizeof(a[0]));
            offset += n * sizeof(a[0]);
        }
        return true;
    };
    if (!take(v.probes, h.count) || !take(v.cells, (x.flags & 1) ? CellCount(h.grid) : 0) ||
        !take(v.bricks, x.brickCount) || !take(v.visibility, (x.flags & 1) ? h.count : 0) ||
        !take(v.transfer, (x.flags & 2) ? h.count : 0) || !take(v.sun, (x.flags & 4) ? h.count : 0) ||
        (h.version == 3 && !take(v.children, (bytes.size() - offset) / 4)) || offset != bytes.size() || !v.Valid())
        return false;
    volume = std::move(v);
    return true;
}

bool LoadProbeVolume(const char* path, FProbeVolume& volume)
{
    if (!path || !*path)
        return false;
    std::ifstream file(std::filesystem::u8path(path), std::ios::binary | std::ios::ate);
    auto size = file.tellg();
    if (size <= 0 || size > std::streamoff(maxBytes))
        return false;
    Vector<unsigned char> bytes(static_cast<size_t>(size), GLOBAL_ALLOC);
    file.seekg(0);
    return file.read(reinterpret_cast<char*>(bytes.data()), size) && DecodeProbeVolume(bytes, volume);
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
        fs::rename(temp, target, ec);
        if (!ec)
            return true;
    }
    fs::remove(temp, ec);
    return false;
}
