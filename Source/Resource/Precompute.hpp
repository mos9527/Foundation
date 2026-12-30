#pragma once
#include <Core/Container.hpp>
#include <Core/JobSystem.hpp>
#include <Math/Math.hpp>
#include "GeometryData.h"
#include "Texture.hpp"
using namespace Foundation;
using namespace Core;
using namespace Math;


struct AliasTable
{
    Vector<GSAlias> mBins;
    AliasTable(Span<const float> f, Allocator* alloc);
    // Index into mBins
    uint Sample(float u, float& pdf) const;
    float PDF(uint sample) const { return mBins[sample].prob; }
};
[[nodiscard]] bool AliasTableRunSelfTests(Allocator* alloc, String* outError = nullptr);
// https://www.pbr-book.org/4ed/Sampling_Algorithms/Sampling_1D_Functions#eq:piecewise-step-integral
struct PiecewiseConstant1D
{
    Vector<float> mF, mCDF;
    float mInt;
    PiecewiseConstant1D(Span<const float> f, Allocator* alloc);

    float Int() const { return mInt; }
    // Uniform location in [0,1]
    float Sample(float u, float& pdf, uint& offset) const;
    float PDF(float sample) const {
        uint offset = clamp(static_cast<uint>(sample * mF.size()), 0u, static_cast<uint>(mF.size() - 1));
        return mInt > 0.0f ? mF[offset] / mInt : 0.0f;
    }
};
// https://www.pbr-book.org/4ed/Sampling_Algorithms/Sampling_Multidimensional_Functions#PiecewiseConstant2D
struct PiecewiseConstant2D
{
    Vector<float> mF;
    UniquePtr<PiecewiseConstant1D> mMarginal; // p(v)
    Vector<UniquePtr<PiecewiseConstant1D>> mConditional; // p(u|v)

    PiecewiseConstant2D(Span<const float> f, uint nu, uint nv, Allocator* alloc);

    uint2 Domain() const { return { mConditional[0]->mF.size(), mConditional.size() }; }

    float Int() const { return mMarginal->Int(); }
    float2 Sample(float2 u, float& pdf, uint2& offset) const;
    float PDF(float2 sample) const;
};
void PrefilterEnvmapSH9(const FTexture& source, Span<float3> sh9, JobSystem* jobs, Allocator* alloc);
FTexture SamplePanoramaToCubemap(const FTexture& panorama, uint32_t faceSize, JobSystem* jobs, Allocator* alloc);
// RGBA32F cubemap (or panorama) in, RGB9E5 cubemap with sharp mip 0 and GGX mips out.
FTexture PrefilterEnvmapSpecular(const FTexture& source, JobSystem* jobs, Allocator* alloc, float radianceScale = 1.f);
FTexture ReprojectCubemapToPanorama(const FTexture& cube, uint32_t width, JobSystem* jobs, Allocator* alloc);
float ReflectionRoughnessFromMip(uint32_t mip, uint32_t numMips);
float ReflectionMipFromRoughness(float roughness, uint32_t numMips);

enum class EnvironmentSunMode : uint32_t { Off, Auto, Manual };

struct FEnvironmentSunSettings
{
    EnvironmentSunMode mode{EnvironmentSunMode::Off};
    float threshold{10.f}; // Peak RGB in source units, used only in Manual.
    bool operator==(FEnvironmentSunSettings const&) const = default;
};

struct FEnvironmentSun
{
    float3 direction{};  // Light travel direction before azimuth.
    float3 irradiance{};
    float diameter{};    // Radians, zero if the fit was rejected.
    float threshold{};
    float fraction{};
};

struct FEnvironmentProducts
{
    bool sampling{true}, raster{true};
};

struct FEnvironmentLighting
{
    FTexture marginal, conditional, panorama, specular, sky;
    Array<float3, 9> sh{};
    float averageRadiance{1}, skyAverageRadiance{1};
    float radianceScale{1}; // Decode all RGB9E5 products. SH, powers and the CDF use physical values.
    float3 averageColor{1};
    FEnvironmentSun sun{};
    explicit FEnvironmentLighting(Allocator* alloc = GLOBAL_ALLOC)
        : marginal(alloc), conditional(alloc), panorama(alloc), specular(alloc), sky(alloc)
    {
    }
};
void PrepareEnvironmentPanorama(FTexture const& source, FEnvironmentLighting& out, JobSystem* jobs, Allocator* alloc);
void PrepareEnvironmentSampling(FTexture const& source, FEnvironmentLighting& out, JobSystem* jobs, Allocator* alloc);
void PrepareEnvironmentRaster(FTexture const& source, FEnvironmentLighting& out, JobSystem* jobs, Allocator* alloc,
                              FEnvironmentSunSettings settings);
void PrepareEnvironmentMap(FTexture const& source, FEnvironmentLighting& out, JobSystem* jobs, Allocator* alloc,
                           FEnvironmentSunSettings settings = {}, FEnvironmentProducts products = {});
