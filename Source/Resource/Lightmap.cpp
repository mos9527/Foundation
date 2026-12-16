#include "Lightmap.hpp"
#include <Core/UUID.hpp>
#include <Math/Quantize.hpp>
#include <filesystem>
#include <fstream>
#include <glm/gtc/packing.hpp>

namespace
{
    struct Header
    {
        uint32_t magic, version, size, bindings, samples, bounces, indirect, cornerCount;
        uint64_t sourceHash, checksum;
    };
    constexpr uint32_t Authored = 0x314d4c46; // FLM1
    constexpr uint32_t Generated = 0x324d4c46; // FLM2
    constexpr uint32_t MeshLocal = 0x334d4c46; // FLM3
    static_assert(sizeof(float2) == 8);
    static_assert(sizeof(Header) == 48 && sizeof(FLightmapBinding) == 24 && sizeof(FLightmapTexel) == 28);
    static_assert(std::endian::native == std::endian::little);
    uint64_t Checksum(Header const& h, const void* bindings, const void* corners, const void* texels)
    {
        auto hash = FNV1a64(&h, offsetof(Header, checksum));
        hash = FNV1a64CombineBytes(hash, bindings, size_t(h.bindings) * sizeof(FLightmapBinding));
        hash = FNV1a64CombineBytes(hash, corners, size_t(h.cornerCount) * sizeof(float2));
        return FNV1a64CombineBytes(hash, texels, size_t(h.size) * h.size * sizeof(FLightmapTexel));
    }
} // namespace

float3 FLightmapSample::Evaluate(float3 n) const
{
    return max(float3(0), .2820947918f * dc + .4886025119f * (y * n.y + z * n.z + x * n.x));
}

bool FLightmapTexel::Pack(const float4* p)
{
    for (int c = 0; c < 3; ++c)
        if (!(p[0][c] >= 0 && p[0][c] <= 65408))
            return false;
    dc = quantizeRGB9E5(float3(p[0]));
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 4; ++j)
        {
            float v = p[1 + i][j];
            if (!(std::abs(v) <= 65504) || (j == 3 && v < 0))
                return false;
            bands[i][j] = glm::packHalf1x16(v);
        }
    return true;
}

FLightmapSample FLightmapTexel::Unpack() const
{
    auto band = [&](int i)
    {
        return float3(glm::unpackHalf1x16(bands[i][0]), glm::unpackHalf1x16(bands[i][1]),
                      glm::unpackHalf1x16(bands[i][2]));
    };
    // Decode the shared exponent directly, including exponent zero.
    auto rgb = float3(dc & 511u, (dc >> 9) & 511u, (dc >> 18) & 511u) * std::ldexp(1.f, int(dc >> 27) - 24);
    return {rgb,
            band(0),
            band(1),
            band(2),
            {glm::unpackHalf1x16(bands[0][3]), glm::unpackHalf1x16(bands[1][3]), glm::unpackHalf1x16(bands[2][3])}};
}

FLightmapSample FLightmap::Sample(float2 uv) const
{
    float2 p = clamp(uv * float(size) - .5f, float2(0), float2(float(size - 1)));
    FLightmapSample result;
    for (uint32_t j = 0; j < 2; ++j)
        for (uint32_t i = 0; i < 2; ++i)
        {
            auto u = std::min(uint32_t(p.x) + i, size - 1), v = std::min(uint32_t(p.y) + j, size - 1);
            auto s = texels[v * size + u].Unpack();
            float w = (i ? fract(p.x) : 1 - fract(p.x)) * (j ? fract(p.y) : 1 - fract(p.y));
            result.dc += w * s.dc;
            result.x += w * s.x;
            result.y += w * s.y;
            result.z += w * s.z;
            result.reference += w * s.reference;
        }
    return result;
}

bool FLightmap::Valid() const
{
    if (!size || size > MaxSize || texels.size() != size_t(size) * size || !samples || samples > (1u << 20) ||
        bounces > 16 || bindings.empty() || bindings.size() > (1u << 20))
        return false;
    for (size_t i = 0; i < bindings.size(); ++i)
    {
        auto& b = bindings[i];
        if (i && bindings[i - 1].instance >= b.instance)
            return false;
        for (int j = 0; j < 2; ++j)
            if (!(b.scale[j] > 0 && b.offset[j] >= 0 && b.scale[j] + b.offset[j] <= 1.000001f))
                return false;
    }
    if ((meshLocal && !cornerUV.empty()) || cornerUV.size() > UINT32_MAX || cornerUV.size() % 3)
        return false;
    for (auto uv : cornerUV)
        if (!(uv.x >= 0 && uv.x <= 1 && uv.y >= 0 && uv.y <= 1))
            return false;
    for (auto& t : texels)
        for (auto& band : t.bands)
        {
            if (band[3] > 0x8000)
                return false;
            for (auto v : band)
                if ((v & 0x7c00) == 0x7c00)
                    return false;
        }
    return true;
}

bool LoadLightmap(const char* path, FLightmap& result)
{
    if (!path || !*path)
        return false;
    auto file = AssetBytes::Open(path);
    if (!file || file.size() < sizeof(Header))
        return false;
    Header h;
    std::memcpy(&h, file.data(), sizeof(h));
    const bool authored = h.magic == Authored && h.version == 1 && h.cornerCount == 0;
    const bool generated = h.magic == Generated && h.version == 2 && h.cornerCount && h.cornerCount % 3 == 0;
    const bool local = h.magic == MeshLocal && h.version == 3 && !h.cornerCount;
    if ((!authored && !generated && !local) || h.indirect > 1 || !h.size || h.size > FLightmap::MaxSize || !h.bindings ||
        h.bindings > (1u << 20))
        return false;
    const size_t corners = sizeof(h) + h.bindings * sizeof(FLightmapBinding);
    const uint64_t offset = corners + uint64_t(h.cornerCount) * sizeof(float2);
    if (file.size() != offset + size_t(h.size) * h.size * sizeof(FLightmapTexel) ||
        h.checksum != Checksum(h, file.data() + sizeof(h), file.data() + corners, file.data() + offset))
        return false;
    FLightmap map{h.sourceHash, h.size, h.samples, h.bounces, h.indirect != 0};
    map.meshLocal = local;
    map.bindings.resize(h.bindings);
    map.cornerUV.resize(h.cornerCount);
    map.texels.resize(size_t(h.size) * h.size);
    std::memcpy(map.bindings.data(), file.data() + sizeof(h), corners - sizeof(h));
    if (h.cornerCount)
        std::memcpy(map.cornerUV.data(), file.data() + corners, offset - corners);
    std::memcpy(map.texels.data(), file.data() + offset, file.size() - offset);
    if (!map.Valid())
        return false;
    result = std::move(map);
    return true;
}

bool SaveLightmap(const char* path, const FLightmap& map)
{
    if (!path || !*path || !map.Valid())
        return false;
    const bool generated = !map.cornerUV.empty();
    Header h{map.meshLocal ? MeshLocal : generated ? Generated : Authored,
             map.meshLocal ? 3u : generated ? 2u : 1u,
             map.size,
             uint32_t(map.bindings.size()),
             map.samples,
             map.bounces,
             map.indirectOnly,
             uint32_t(map.cornerUV.size()),
             map.sourceHash,
             0};
    h.checksum = Checksum(h, map.bindings.data(), map.cornerUV.data(), map.texels.data());
    namespace fs = std::filesystem;
    auto temp = fs::u8path(path);
    char uuid[40];
    temp += ".";
    temp += FUUID::Generate().Format(uuid, sizeof(uuid));
    temp += ".tmp";
    std::ofstream f(temp, std::ios::binary);
    if (!f)
        return false;
    f.write(reinterpret_cast<const char*>(&h), sizeof(h));
    f.write(reinterpret_cast<const char*>(map.bindings.data()), sizeof(FLightmapBinding) * map.bindings.size());
    if (generated)
        f.write(reinterpret_cast<const char*>(map.cornerUV.data()), sizeof(float2) * map.cornerUV.size());
    f.write(reinterpret_cast<const char*>(map.texels.data()), sizeof(FLightmapTexel) * map.texels.size());
    f.close();
    auto name = temp.u8string();
    if (f.good() &&
        !Foundation::Platform::ReplaceFileGeneration({reinterpret_cast<const char*>(name.data()), name.size()}, path))
        return true;
    std::error_code ec;
    fs::remove(temp, ec);
    return false;
}
