#pragma once
#include <Core/AssetArray.hpp>
#include <Math/Math.hpp>

using namespace Foundation::Core;
using namespace Foundation::Math;

// One square atlas. Instance and primitive refer to the matching source revision.
struct FLightmapBinding
{
    uint32_t instance{}, primitive{};
    float2 scale{1}, offset{};
    bool operator==(const FLightmapBinding&) const = default;
};

// One covered receiver in the source atlas. Never serialized.
struct FLightmapSurface
{
    float3 position;
    uint32_t pixel;
    float3 geometric, normal;
};

struct FLightmapSample
{
    float3 dc{}, y{}, z{}, x{}, reference{};
    float3 Evaluate(float3 normal) const;
};

struct FLightmapTexel
{
    uint32_t dc{}; // RGB9E5
    uint16_t bands[3][4]{}; // Signed Y, Z, X. Alpha stores the three Eref channels.
    bool Pack(const float4* planes);
    FLightmapSample Unpack() const;
};

struct FLightmap
{
    static constexpr uint32_t MaxSize = 4096;
    uint64_t sourceHash{};
    uint32_t size{}, samples{}, bounces{};
    bool indirectOnly{};
    Vector<FLightmapBinding> bindings{GLOBAL_ALLOC};
    bool meshLocal{}; // FLM3 references the UV1 stream of the cooked mesh by sourceHash.
    // Legacy FLM2 files store a UV per source index in binding order.
    Vector<float2> cornerUV{GLOBAL_ALLOC};
    Vector<FLightmapTexel> texels{GLOBAL_ALLOC};

    bool Valid() const;
    FLightmapSample Sample(float2 uv) const;
};

bool LoadLightmap(const char* path, FLightmap& result);
bool SaveLightmap(const char* path, const FLightmap& map);
