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
    uint64_t Checksum(Header const& h, const void* data)
    {
        auto hash = FNV1a64CombineBytes(kFNV1a64OffsetBasis, &h, offsetof(Header, checksum));
        return FNV1a64CombineBytes(hash, data, h.count * sizeof(FProbeSH));
    }
} // namespace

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

bool FProbeVolume::Valid() const
{
    if (probes.empty() || grid.Size() != probes.size())
        return false;
    for (auto const& p : probes)
    {
        if (p.rgb[27] != 0)
            return false;
        for (auto v : p.rgb)
            if ((v & 0x7c00) == 0x7c00)
                return false;
    }
    return true;
}

bool EncodeProbeVolume(FProbeVolume const& volume, Vector<unsigned char>& bytes)
{
    if (!volume.Valid())
        return false;
    Header h{magic, 1, volume.grid.Size(), volume.grid, 0};
    h.checksum = Checksum(h, volume.probes.data());
    bytes.resize(sizeof(h) + h.count * sizeof(FProbeSH));
    std::memcpy(bytes.data(), &h, sizeof(h));
    std::memcpy(bytes.data() + sizeof(h), volume.probes.data(), bytes.size() - sizeof(h));
    return true;
}

bool DecodeProbeVolume(Span<const unsigned char> bytes, FProbeVolume& volume)
{
    Header h{};
    if (bytes.size() < sizeof(h))
        return false;
    std::memcpy(&h, bytes.data(), sizeof(h));
    if (h.tag != magic || h.version != 1 || !h.count || h.grid.Size() != h.count ||
        bytes.size() != sizeof(h) + h.count * sizeof(FProbeSH) || h.checksum != Checksum(h, bytes.data() + sizeof(h)))
        return false;
    FProbeVolume result;
    result.grid = h.grid;
    result.probes.resize(h.count);
    std::memcpy(result.probes.data(), bytes.data() + sizeof(h), h.count * sizeof(FProbeSH));
    if (!result.Valid())
        return false;
    volume = std::move(result);
    return true;
}

bool LoadProbeVolume(const char* path, FProbeVolume& volume)
{
    if (!path || !*path)
        return false;
    std::ifstream file(std::filesystem::u8path(path), std::ios::binary | std::ios::ate);
    auto size = file.tellg();
    if (size <= 0 || size > std::streamoff(sizeof(Header) + maxProbes * sizeof(FProbeSH)))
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
