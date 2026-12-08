#pragma once
#include <Core/Container.hpp>
#include <Math/Math.hpp>

using namespace Foundation::Core;
using namespace Foundation::Math;

// Uniform cell-centered static field, X fastest. Nine real RGB SH coefficients, cosine convolved / pi.
// Each probe occupies 14 words. The last half is reserved and must be zero.
struct FProbeSH
{
    uint16_t rgb[28]{};
};
struct FProbeGrid
{
    float3 lower{}, upper{};
    uint3 counts{4};
    [[nodiscard]] uint32_t Size() const;
};
struct FProbeVolume
{
    FProbeGrid grid{};
    Vector<FProbeSH> probes{GLOBAL_ALLOC};
    [[nodiscard]] bool Valid() const;
};

bool EncodeProbeVolume(FProbeVolume const& volume, Vector<unsigned char>& bytes);
bool DecodeProbeVolume(Span<const unsigned char> bytes, FProbeVolume& volume);
bool LoadProbeVolume(const char* path, FProbeVolume& volume);
bool SaveProbeVolume(const char* path, FProbeVolume const& volume);
