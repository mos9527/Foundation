/**
 * @file
 * @brief Probe grids, baked transfer coefficients and sky visibility.
 * @note References:
 *  - Precomputed Lighting in Call of Duty Infinite Warfare
 *    - https://research.activision.com/publications/archives/precomputed-lighting-in-call-of-dutyinfinite-warfare
 *  - Adaptive probe layouts in Unreal Volumetric Lightmaps and Unity Adaptive Probe Volumes
 *    - https://dev.epicgames.com/documentation/en-us/unreal-engine/volumetric-lightmaps-in-unreal-engine
 *    - https://unity.com/blog/engine-platform/new-ways-of-applying-global-illumination-in-unity-6
 *  - Time-of-day lighting in Horizon Zero Dawn and The Division
 *    - https://80.lv/articles/horizon-zero-dawn-interview-with-the-team
 *    - https://www.gdcvault.com/play/1023273/Global-Illumination-in-Tom-Clancy
 *  - Ghost of Tsushima, Real-Time Samurai Cinema, slides 23-24 on bounced skylight
 *    - https://advances.realtimerendering.com/s2021/jpatry_advances2021/index.html#/23
 */

#pragma once
#include <Core/AssetArray.hpp>
#include <Math/Math.hpp>

using namespace Foundation::Core;
using namespace Foundation::Math;

// Nine real RGB SH coefficients, cosine convolved / pi.
// Each probe occupies 14 words. The last half is reserved and must be zero.
struct FProbeSH
{
    uint16_t rgb[28]{};
};
struct FProbeGrid
{
    float3 lower{}, upper{};
    // Vertex counts, X fastest. The first and last vertices lie on the bounds.
    uint3 counts{4};
    // Bounds are in metres along these unit axes. A scaled parent can skew them.
    // Multiplying a grid-space point by axes gives its world position.
    mat3 axes{1};
    [[nodiscard]] bool ValidAxes() const;
    [[nodiscard]] float3 FaceDistances() const; // Perpendicular metres per unit along each axis.
    [[nodiscard]] Array<float3, 8> Corners() const;
    void ForEachEdge(auto&& edge) const
    {
        auto corners = Corners();
        for (int i = 0; i < 8; ++i)
            for (int bit : {1, 2, 4})
                if (!(i & bit))
                    edge(corners[i], corners[i | bit]);
    }
    [[nodiscard]] uint32_t Size() const;
    [[nodiscard]] float3 Step() const { return (upper - lower) / float3(counts - 1u); }
    bool operator==(FProbeGrid const&) const = default;
    // Round up so the actual spacing never exceeds the requested world-space size.
    void SetSpacing(float meters);
};
// Each subdivision divides a cell into 3 x 3 x 3 cells. Neighboring bricks share indices on a 3x finer lattice.
struct FProbeBrick
{
    uint32_t index[64]{};
};
// One corner mask per octant. Both octants and bits use x + 2*y + 4*z.
using FProbeCellVisibility = Array<uint8_t, 8>;
struct FProbeTransfer
{
    uint16_t sky[9]{}; // Scalar L2 visibility, before cosine convolution.
    uint16_t bounce[4][27]{}; // L1 incident sky to convolved RGB L2.
};
struct FProbeSun
{
    uint16_t response[5][27]{};
};
struct FProbeVolume
{
    static constexpr uint32_t FormatVersion = 13;
    static constexpr uint32_t MaxFaceWordsPerCell = 1 + 2 * 6;
    enum BakeOption : uint32_t
    {
        AdaptiveLayout = 1u << 0,
        AdaptiveSamples = 1u << 1,
        SecondLevel = 1u << 2,
        SurfaceCache = 1u << 3,
        LightBVH = 1u << 4,
        SunAzimuth = 1u << 5,
        ProbeCapShift = 8,
        OptionFlagsMask = AdaptiveLayout | AdaptiveSamples | SecondLevel | SurfaceCache | LightBVH | SunAzimuth
    };
    FProbeGrid grid{};
    AssetArray<FProbeSH> probes{GLOBAL_ALLOC};
    // One bit per base cell touched by an authored box. Omitted for full coverage.
    AssetArray<uint32_t> coverage{GLOBAL_ALLOC};
    AssetArray<uint32_t> cells{GLOBAL_ALLOC}; // X fastest, ~0u means coarse.
    AssetArray<uint32_t> children{GLOBAL_ALLOC}; // Optional, 27 child indices per first-level brick.
    AssetArray<FProbeBrick> bricks{GLOBAL_ALLOC};
    // Missing same-level neighbors inside the grid. Bit (dx+1) + 3*(dy+1) + 9*(dz+1).
    AssetArray<uint32_t> brickNeighbors{GLOBAL_ALLOC};
    AssetArray<uint32_t> validity{GLOBAL_ALLOC}; // One bit per unique probe. Uniform fields omit the array.
    // Final world-space gather locations for exact visibility, one per classified probe.
    AssetArray<float3> samplePositions{GLOBAL_ALLOC};
    // Two little-endian words per cell, with invalid corners removed. Base cells then 27 per brick.
    AssetArray<FProbeCellVisibility> cellVisibility{GLOBAL_ALLOC};
    // One header per cell (relative word offset << 6 | side bits), then
    // two XOR words per changed side in -X,+X,-Y,+Y,-Z,+Z order.
    AssetArray<uint32_t> sharedFaces{GLOBAL_ALLOC};
    // Classified fields without octant tests use just one corner mask per cell, four per word.
    AssetArray<uint32_t> cellValidity{GLOBAL_ALLOC};
    // Call after baking the topology, raw octant visibility and final probe validity.
    [[nodiscard]] bool FinalizeSampling();
    [[nodiscard]] bool CellCovered(uint32_t cell) const
    {
        return coverage.empty() || (coverage[cell / 32] & (1u << (cell % 32))) != 0;
    }
    [[nodiscard]] bool ProbeValid(uint32_t id) const
    {
        return validity.empty() || (validity[id / 32] & (1u << (id % 32))) != 0;
    }
    AssetArray<FProbeTransfer> transfer{GLOBAL_ALLOC};
    AssetArray<FProbeSun> sun{GLOBAL_ALLOC};
    float3 sunCenter{}, sunTangent{};
    float sunHalfArc{}; // Radians. Five samples along a great circle or the HDRI's azimuth.
    [[nodiscard]] bool AzimuthSun() const { return (bakeOptions & SunAzimuth) != 0; }
    uint32_t paths{}, bounces{};
    uint32_t bakeOptions{}; // BakeOption flags in bits 0..5, probe cap in bits 8..28.
    uint64_t sourceHash{};
    uint64_t layoutHash{}; // Visible placement boxes and scene spacing, zero for a standalone grid.
    // World-space light travel directions. Angles are radians from the middle response.
    [[nodiscard]] float ProjectSunAngle(float3 direction) const;
    [[nodiscard]] float3 SunDirection(float angle) const;
    [[nodiscard]] size_t StorageBytes() const;
    [[nodiscard]] bool Valid() const;
};

bool EncodeProbeVolume(FProbeVolume const& volume, Vector<unsigned char>& bytes);
bool DecodeProbeVolume(Span<const unsigned char> bytes, FProbeVolume& volume, AssetBytes backing = {});
bool LoadProbeVolume(const char* path, FProbeVolume& volume);
bool SaveProbeVolume(const char* path, FProbeVolume const& volume);
