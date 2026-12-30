#include "Precompute.hpp"
#include <Core/JobSystem.hpp>
#include <Math/Quantize.hpp>
#include <cmath>
#include <numbers>
// Vose
AliasTable::AliasTable(Span<const float> f, Allocator* alloc) : mBins(f.size(), alloc)
{
    CHECK_MSG(!f.empty(), "AliasTable requires at least one weight");
    // Normalize
    const uint n = f.size();
    const double sum = std::accumulate(f.begin(), f.end(), 0.0);
    for (uint i = 0; i < n; ++i)
        mBins[i].prob = sum > 0.0 ? f[i] / sum : 1.0 / n;
    // Two-halves by average
    // p_under (<1), p_over(>1) stores prob mass, therefore *n
    Vector<Pair<double, uint>> under(alloc), over(alloc);
    under.reserve(n);
    over.reserve(n);
    for (uint i = 0; i < n; ++i)
    {
        double prob = mBins[i].prob * n;
        if (prob >= 1.0)
            over.push_back({prob, i});
        else
            under.push_back({prob, i});
    }
    // Pair under & over
    while (!under.empty() && !over.empty())
    {
        const auto [p_under, i_under] = under.back();
        const auto [p_over, i_over] = over.back();
        // p_under can always be stored as prob (<1)
        mBins[i_under].select = p_under;
        // Excessive prob comes from over
        mBins[i_under].alias = i_over;
        under.pop_back(), over.pop_back();
        // One bin consumes 1 mass
        double excess = p_over + p_under - 1.0;
        // Return to queue
        if (excess < 1.0)
            under.push_back({excess, i_over});
        else
            over.push_back({excess, i_over});
    }
    // Remaining bins
    // Don't have anything to pair with (e.g. uniform input)
    // Alias to themselves
    for (const auto& [p, i] : under)
        mBins[i].select = 1.0f, mBins[i].alias = i;
    for (const auto& [p, i] : over)
        mBins[i].select = 1.0f, mBins[i].alias = i;
}
uint AliasTable::Sample(float u, float& pdf) const
{
    const uint n = mBins.size();
    uint i = std::min(static_cast<uint>(u * n), n - 1);
    // Get another i.i.d. for i or its alias
    u = u * n - i;
    // Self or alias?
    if (u >= mBins[i].select)
        i = mBins[i].alias;
    pdf = mBins[i].prob;
    return i;
}
bool AliasTableRunSelfTests(Allocator* alloc, String* outError)
{
    auto Fail = [&](char const* message)
    {
        if (outError)
            *outError = message;
        return false;
    };
    auto Test = [&](Span<const float> values)
    {
        AliasTable table(values, alloc);
        float sum = 0.0f;
        for (uint32_t i = 0; i < values.size(); ++i)
            sum += table.PDF(i);
        if (std::abs(sum - 1.0f) > 1e-5f)
            return Fail("AliasTable PMF does not sum to one");
        for (uint32_t i = 0; i < 64u; ++i)
        {
            float pdf;
            uint32_t selected = table.Sample((static_cast<float>(i) + 0.5f) / 64.0f, pdf);
            if (selected >= values.size() || std::abs(pdf - table.PDF(selected)) > 1e-7f)
                return false;
        }
        return true;
    };
    Array<float, 4> uniform{1.0f, 1.0f, 1.0f, 1.0f};
    Array<float, 4> skewed{1.0f, 2.0f, 4.0f, 8.0f};
    Array<float, 4> zero{0.0f, 0.0f, 0.0f, 0.0f};
    if (!Test(uniform) || !Test(skewed) || !Test(zero))
        return Fail("AliasTable sample/PDF mismatch");
    Array<float, 1> single{1.0f};
    AliasTable one(single, alloc);
    float pdf;
    if (one.Sample(0.75f, pdf) != 0u || pdf != 1.0f)
        return Fail("AliasTable single-bin mismatch");
    return true;
}
PiecewiseConstant1D::PiecewiseConstant1D(Span<const float> f, Allocator* alloc) :
    mF(f.begin(), f.end(), alloc), mCDF(f.size(), alloc)
{
    const uint n = f.size();
    mCDF[0] = abs(f[0]) / n;
    for (uint i = 1; i < n; ++i)
        mCDF[i] = mCDF[i - 1] + abs(f[i]) / n;

    mInt = mCDF.back();
    if (mInt == 0.0f) // Uniform if PDF=0 across the domain
        for (uint i = 0; i < n; ++i)
            mCDF[i] = static_cast<float>(i + 1) / n;
    else
    {
        for (uint i = 0; i < n - 1; ++i)
            mCDF[i] /= mInt;
        mCDF.back() = 1.0f;
    }
}
float PiecewiseConstant1D::Sample(float u, float& pdf, uint& offset) const
{
    const uint n = mF.size();
    offset = Ranges::upper_bound(mCDF, u) - mCDF.begin();
    offset = clamp(offset, 0u, n - 1);

    const float l = offset == 0 ? 0.0f : mCDF[offset - 1];
    const float h = mCDF[offset];
    pdf = mInt > 0.0f ? mF[offset] / mInt : 0.0f;

    // Lerp between straddled values
    const float du = (h > l) ? (u - l) / (h - l) : 0.0f;
    return (offset + du) / n;
}
PiecewiseConstant2D::PiecewiseConstant2D(Span<const float> f, uint nu, uint nv, Allocator* alloc) :
    mF(f.begin(), f.end(), alloc), mConditional(alloc)
{
    CHECK(f.size() == nu * nv);
    for (uint v = 0; v < nv; v++)
        mConditional.emplace_back(ConstructUnique<PiecewiseConstant1D>(alloc, f.subspan(v * nu, nu), alloc));
    Vector<float> marginal(nv, alloc);
    for (uint v = 0; v < nv; v++)
        marginal[v] = mConditional[v]->mInt;
    mMarginal = ConstructUnique<PiecewiseConstant1D>(alloc, marginal, alloc);
}
float2 PiecewiseConstant2D::Sample(float2 u, float& pdf, uint2& offset) const
{
    float2 pdfs, res;
    res.y = mMarginal->Sample(u.y, pdfs.y, offset.y);
    res.x = mConditional[offset.y]->Sample(u.x, pdfs.x, offset.x);
    pdf = pdfs.x * pdfs.y; // p(u,v) = p(v) * p(u|v)
    return res;
}
float PiecewiseConstant2D::PDF(float2 sample) const
{
    const uint2 domain = Domain();
    uint2 offset = {sample.x * domain.x, sample.y * domain.y};
    offset = clamp(offset, uint2(0), domain - uint2(1));
    return mMarginal->Int() > 0.0f ? mConditional[offset.y]->mF[offset.x] / mMarginal->Int() : 0.0f;
}
namespace
{
    constexpr float kReflectionRoughestMip = 1.0f;
    constexpr float kReflectionRoughnessMipScale = 1.2f;
    constexpr float kPi = std::numbers::pi_v<float>;
    constexpr float kInvPi = 1.0f / kPi;

    void SHEvalBasis9(float3 d, float y[9])
    {
        float x = d.x, yv = d.y, z = d.z;
        float x2 = x * x, y2 = yv * yv, z2 = z * z;
        y[0] = 0.2820947917738781f;
        y[1] = 0.4886025119029199f * yv;
        y[2] = 0.4886025119029199f * z;
        y[3] = 0.4886025119029199f * x;
        y[4] = 1.0925484305920790f * x * yv;
        y[5] = 1.0925484305920790f * yv * z;
        y[6] = 0.3153915652525200f * (3.0f * z2 - 1.0f);
        y[7] = 1.0925484305920790f * x * z;
        y[8] = 0.5462742152960395f * (x2 - y2);
    }
    constexpr float kSHConvScale[9] = {kPi,        2.0f * kPi / 3.0f, 2.0f * kPi / 3.0f, 2.0f * kPi / 3.0f, kPi / 4.0f,
                                       kPi / 4.0f, kPi / 4.0f,        kPi / 4.0f,        kPi / 4.0f};
    float2 Hammersley2D(uint32_t i, uint32_t n)
    {
        uint32_t bits = i;
        bits = (bits << 16u) | (bits >> 16u);
        bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
        bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
        bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
        bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
        float v = static_cast<float>(bits) * 2.3283064365386963e-10f; // 1/2^32
        return {static_cast<float>(i) / static_cast<float>(n), v};
    }
    float3 CosineSampleHemisphere(float2 e)
    {
        float r = std::sqrt(e.x);
        float phi = 2.0f * kPi * e.y;
        return {r * std::cos(phi), r * std::sin(phi), std::sqrt(std::max(0.0f, 1.0f - r * r))};
    }
    float3 ImportanceSampleGGX(float2 e, float a2)
    {
        float phi = 2.0f * kPi * e.x;
        float cosTheta2 = (1.0f - e.y) / (1.0f + (a2 - 1.0f) * e.y);
        float cosTheta = std::sqrt(std::clamp(cosTheta2, 0.0f, 1.0f));
        float sinTheta = std::sqrt(std::max(0.0f, 1.0f - cosTheta2));
        return {sinTheta * std::cos(phi), sinTheta * std::sin(phi), cosTheta};
    }
} // namespace
float ReflectionRoughnessFromMip(uint32_t mip, uint32_t numMips)
{
    float levelFrom1x1 = static_cast<float>(numMips - 1 - mip);
    return std::exp2((kReflectionRoughestMip - levelFrom1x1) / kReflectionRoughnessMipScale);
}
float ReflectionMipFromRoughness(float roughness, uint32_t numMips)
{
    float levelFrom1x1 = kReflectionRoughestMip - kReflectionRoughnessMipScale * std::log2(std::max(roughness, 0.001f));
    return static_cast<float>(numMips - 1) - levelFrom1x1;
}
template<class Fn>
static void EnvironmentRows(JobSystem* jobs, char const* label, size_t count, Fn&& fn)
{
    if (!jobs || !jobs->GetWorkerCount() || count < 2)
    {
        fn(0, count);
        return;
    }
    size_t grain = std::max<size_t>(1, count / std::max<size_t>(1, jobs->GetMaxConcurrency() * 4));
    jobs->Wait(jobs->ParallelFor(label, count, grain,
        [&](size_t begin, size_t end, JobContext&) { fn(begin, end); }));
}

void PrefilterEnvmapSH9(const FTexture& source, Span<float3> sh9, JobSystem* jobs, Allocator* alloc)
{
    CHECK(alloc != nullptr);
    CHECK(sh9.size() == 9);
    CHECK_MSG(source.GetFormat() == RHIResourceFormat::R32G32B32A32SignedFloat,
              "Envmap prefilter expects RGBA32F. Got {}", source.GetFormat());
    using SHRow = Array<float3, 9>;
    if (source.GetViewDimension() == RHITextureDimension::ECube)
    {
        const uint32_t size = source.GetWidth();
        CHECK(size == source.GetHeight() && source.GetNumLayers() == 6);
        const float4* faces[6]{};
        for (uint32_t f = 0; f < 6; ++f)
            faces[f] = reinterpret_cast<const float4*>(source.GetSubresource(0, f).data());
        Vector<SHRow> rows(static_cast<size_t>(6) * size, SHRow{}, alloc);
        EnvironmentRows(jobs, "CubeSH", rows.size(), [&](size_t begin, size_t end)
            {
                for (size_t row = begin; row < end; ++row)
                {
                    uint32_t face = static_cast<uint32_t>(row / size);
                    uint32_t y = static_cast<uint32_t>(row % size);
                    float v = (static_cast<float>(y) + 0.5f) / size;
                    const float4* src = faces[face] + static_cast<size_t>(y) * size;
                    for (uint32_t x = 0; x < size; ++x)
                    {
                        float u = (static_cast<float>(x) + 0.5f) / size;
                        float3 dir = CubeFaceUVToDirection(face, u, v);
                        float dw = CubeTexelSolidAngle(x, y, size);
                        float yb[9];
                        SHEvalBasis9(dir, yb);
                        float3 rad = float3(src[x]);
                        for (int b = 0; b < 9; ++b)
                            rows[row][b] += rad * yb[b] * dw;
                    }
                }
            });
        for (float3& coeff : sh9)
            coeff = float3(0.0f);
        for (SHRow const& row : rows)
            for (int b = 0; b < 9; ++b)
                sh9[b] += row[b];
        for (int b = 0; b < 9; ++b)
            sh9[b] *= kSHConvScale[b] * kInvPi;
        return;
    }
    const uint32_t width = source.GetWidth();
    const uint32_t height = source.GetHeight();
    auto pixels = source.GetSubresource(0, 0);
    Vector<SHRow> rows(height, SHRow{}, alloc);
    EnvironmentRows(jobs, "EnvSH", height, [&](size_t begin, size_t end)
        {
            for (size_t y = begin; y < end; ++y)
            {
                float v = (static_cast<float>(y) + 0.5f) / height;
                float theta = v * kPi;
                float sinTheta = std::sin(theta);
                float dw = (kPi / height) * (2.0f * kPi / width) * sinTheta;
                for (uint32_t x = 0; x < width; ++x)
                {
                    float u = (x + 0.5f) / width;
                    float3 dir = EquirectUVToDirection({u, v});
                    float yb[9];
                    SHEvalBasis9(dir, yb);
                    float4 p;
                    std::memcpy(&p, pixels.data() + (y * width + x) * sizeof(p), sizeof(p));
                    float3 rad = {p.x, p.y, p.z};
                    for (int b = 0; b < 9; ++b)
                        rows[y][b] += rad * yb[b] * dw;
                }
            }
        });
    for (float3& coeff : sh9)
        coeff = float3(0.0f);
    for (SHRow const& row : rows)
        for (int b = 0; b < 9; ++b)
            sh9[b] += row[b];
    for (int b = 0; b < 9; ++b)
        sh9[b] *= kSHConvScale[b] * kInvPi;
}

FTexture SamplePanoramaToCubemap(const FTexture& panorama, uint32_t faceSize, JobSystem* jobs, Allocator* alloc)
{
    CHECK_MSG(panorama.GetFormat() == RHIResourceFormat::R32G32B32A32SignedFloat &&
                  panorama.GetViewDimension() == RHITextureDimension::E2D,
              "Panorama-to-cubemap expects RGBA32F 2D texture");
    CHECK_MSG(faceSize > 0 && (faceSize & (faceSize - 1)) == 0, "Invalid cubemap face size {}", faceSize);
    const uint32_t width = panorama.GetWidth(), height = panorama.GetHeight();
    FTexture pyramid(alloc);
    pyramid.Initialize(panorama.GetFormat(), RHITextureDimension::E2D, width, height, 1, 1, 1);
    auto base = panorama.GetSubresource(0, 0);
    pyramid.bytes.assign(base.begin(), base.end());
    pyramid.GenerateMips();
    const uint32_t numMips = pyramid.GetNumMips();
    Vector<uint32_t> mipW(numMips, alloc), mipH(numMips, alloc);
    Vector<const float4*> mipPtrs(numMips, alloc);
    for (uint32_t m = 0; m < numMips; ++m)
    {
        mipW[m] = std::max(1u, width >> m);
        mipH[m] = std::max(1u, height >> m);
        mipPtrs[m] = reinterpret_cast<const float4*>(pyramid.GetSubresource(m, 0).data());
    }
    FTexture cube(alloc);
    cube.Initialize(RHIResourceFormat::R32G32B32A32SignedFloat, RHITextureDimension::ECube, faceSize, faceSize, 1, 1, 6);
    cube.bytes.resize(cube.GetSize());
    float4* dstFaces[6]{};
    for (uint32_t f = 0; f < 6; ++f)
        dstFaces[f] = reinterpret_cast<float4*>(cube.GetSubresource(0, f).data());
    const float basePanoScale = (kPi / height) * (2.0f * kPi / width);
    EnvironmentRows(jobs, "EnvToCube", static_cast<size_t>(6) * faceSize, [&](size_t begin, size_t end)
        {
            for (size_t row = begin; row < end; ++row)
            {
                uint32_t face = static_cast<uint32_t>(row / faceSize);
                uint32_t y = static_cast<uint32_t>(row % faceSize);
                float v = (static_cast<float>(y) + 0.5f) / faceSize;
                float4* dst = dstFaces[face] + static_cast<size_t>(y) * faceSize;
                for (uint32_t x = 0; x < faceSize; ++x)
                {
                    float u = (static_cast<float>(x) + 0.5f) / faceSize;
                    float3 dir = CubeFaceUVToDirection(face, u, v);
                    float2 uv = EquirectDirectionToUV(dir);
                    float sinTheta = std::sqrt(std::max(0.0f, 1.0f - dir.y * dir.y));
                    float panoSolidAngle = std::max(1e-8f, basePanoScale * sinTheta);
                    float cubeSolidAngle = CubeTexelSolidAngle(x, y, faceSize);
                    float srcMip = std::max(0.0f, 0.5f * std::log2(std::max(1e-12f, cubeSolidAngle / panoSolidAngle)));
                    dst[x] = SampleF32Trilinear(mipPtrs.data(), mipW.data(), mipH.data(), numMips, uv.x, uv.y, srcMip);
                }
            }
        });
    return cube;
}

FTexture PrefilterEnvmapSpecular(const FTexture& source, JobSystem* jobs, Allocator* alloc, float radianceScale)
{
    CHECK_MSG(source.GetFormat() == RHIResourceFormat::R32G32B32A32SignedFloat,
              "Envmap prefilter expects RGBA32F. Got {}", source.GetFormat());
    FTexture converted(alloc);
    const FTexture* cubeSource = &source;
    if (source.GetViewDimension() != RHITextureDimension::ECube)
    {
        uint32_t autoFace =
            std::clamp(std::bit_ceil(std::max(source.GetWidth() / 4u, source.GetHeight() / 2u)), 4u, 1024u);
        converted = SamplePanoramaToCubemap(source, autoFace, jobs, alloc);
        cubeSource = &converted;
    }
    const uint32_t faceSize = cubeSource->GetWidth();
    CHECK(faceSize == cubeSource->GetHeight() && cubeSource->GetNumLayers() == 6);
    FTexture pyramid(alloc);
    pyramid.Initialize(RHIResourceFormat::R32G32B32A32SignedFloat, RHITextureDimension::ECube, faceSize, faceSize, 1, 1, 6);
    pyramid.bytes.resize(pyramid.GetSize());
    for (uint32_t f = 0; f < 6; ++f)
    {
        auto srcFace = cubeSource->GetSubresource(0, f);
        std::memcpy(pyramid.GetSubresource(0, f).data(), srcFace.data(), srcFace.size_bytes());
    }
    pyramid.GenerateMips();
    const uint32_t numMips = pyramid.GetNumMips();

    Vector<uint32_t> mipSizes(numMips, alloc);
    Vector<const float4*> mipFaces(static_cast<size_t>(numMips) * 6u, alloc);
    for (uint32_t m = 0; m < numMips; ++m)
    {
        mipSizes[m] = std::max(1u, faceSize >> m);
        for (uint32_t f = 0; f < 6; ++f)
            mipFaces[static_cast<size_t>(m) * 6u + f] =
                reinterpret_cast<const float4*>(pyramid.GetSubresource(m, f).data());
    }

    FTexture result(alloc);
    // GGX always reads the full-precision cubemap pyramid. Quantize each output level only once.
    result.Initialize(RHIResourceFormat::E5B9G9R9Ufloat, RHITextureDimension::ECube, faceSize, faceSize, 1, numMips, 6);
    result.bytes.resize(result.GetSize());
    uint32_t* sharpFaces[6]{};
    for (uint32_t f = 0; f < 6; ++f)
        sharpFaces[f] = reinterpret_cast<uint32_t*>(result.GetSubresource(0, f).data());
    EnvironmentRows(jobs, "CubeSharp", static_cast<size_t>(6) * faceSize, [&](size_t begin, size_t end)
        {
            for (size_t row = begin; row < end; ++row)
            {
                uint32_t face = static_cast<uint32_t>(row / faceSize);
                size_t y = row % faceSize;
                const float4* src = mipFaces[face] + y * faceSize;
                uint32_t* dst = sharpFaces[face] + y * faceSize;
                for (uint32_t x = 0; x < faceSize; ++x)
                    dst[x] = quantizeRGB9E5(float3(src[x]) / radianceScale);
            }
        });

    const float baseTexelSolidAngle = (4.0f * kPi) / (6.0f * static_cast<float>(faceSize) * static_cast<float>(faceSize));
    for (uint32_t mip = 1; mip < numMips; ++mip)
    {
        const uint32_t mipSize = mipSizes[mip];
        const float roughness = ReflectionRoughnessFromMip(mip, numMips);
        const float a2 = std::pow(roughness, 4.0f);
        const uint32_t numSamples = roughness < 0.1f ? 32u : 64u;
        uint32_t* dstFaces[6]{};
        for (uint32_t f = 0; f < 6; ++f)
            dstFaces[f] = reinterpret_cast<uint32_t*>(result.GetSubresource(mip, f).data());

        EnvironmentRows(jobs, "CubeSpecular", static_cast<size_t>(6) * mipSize,
                        [&](size_t begin, size_t end)
                        {
                            for (size_t row = begin; row < end; ++row)
                            {
                                uint32_t face = static_cast<uint32_t>(row / mipSize);
                                uint32_t y = static_cast<uint32_t>(row % mipSize);
                                float v = (static_cast<float>(y) + 0.5f) / mipSize;
                                uint32_t* dst = dstFaces[face] + static_cast<size_t>(y) * mipSize;
                                for (uint32_t x = 0; x < mipSize; ++x)
                                {
                                    float u = (static_cast<float>(x) + 0.5f) / mipSize;
                                    float3 n = CubeFaceUVToDirection(face, u, v);
                                    float3 up = std::abs(n.y) < 0.999f ? float3(0, 1, 0) : float3(1, 0, 0);
                                    float3 t = normalize(cross(up, n));
                                    float3 b = cross(n, t);
                                    mat3 toWorld(t, b, n);

                                    float4 filtered(0.0f);
                                    float weight = 0.0f;
                                    auto AccumulateSample = [&](float3 l, float pdf)
                                    {
                                        float NoL = l.z;
                                        if (NoL <= 0.0f || pdf <= 0.0f)
                                            return;
                                        float sampleSolidAngle = 1.0f / (numSamples * pdf);
                                        float srcMip = 0.5f * std::log2(sampleSolidAngle / baseTexelSolidAngle);
                                        float3 w = normalize(toWorld * l);
                                        float4 s = SampleCubeF32Trilinear(mipFaces, mipSizes.data(), numMips, w, srcMip);
                                        filtered += s * NoL;
                                        weight += NoL;
                                    };

                                    if (roughness > 0.99f)
                                    {
                                        for (uint32_t i = 0; i < numSamples; ++i)
                                        {
                                            float2 e = Hammersley2D(i, numSamples);
                                            float3 l = CosineSampleHemisphere(e);
                                            AccumulateSample(l, l.z * kInvPi);
                                        }
                                    }
                                    else
                                    {
                                        for (uint32_t i = 0; i < numSamples; ++i)
                                        {
                                            float2 e = Hammersley2D(i, numSamples);
                                            e.y *= 0.995f;
                                            float3 h = ImportanceSampleGGX(e, a2);
                                            float3 l = 2.0f * h.z * h - float3(0, 0, 1);
                                            float NoH = h.z;
                                            float denom = std::pow(1.0f - NoH * NoH * (1.0f - a2), 2.0f);
                                            float pdf = std::max(1e-8f, a2 * NoH / (denom * 4.0f));
                                            AccumulateSample(l, pdf);
                                        }
                                    }
                                    dst[x] = weight > 0.f ? quantizeRGB9E5(float3(filtered) / weight / radianceScale) : 0u;
                                }
                            }
                        });
    }
    return result;
}

FTexture ReprojectCubemapToPanorama(const FTexture& cube, uint32_t width, JobSystem* jobs, Allocator* alloc)
{
    CHECK_MSG(cube.GetViewDimension() == RHITextureDimension::ECube && cube.GetNumLayers() == 6,
              "Reprojection expects a 6-face cubemap");
    uint32_t const size = cube.GetWidth();
    uint32_t const height = std::max(1u, width / 2u);
    Vector<float4> unpacked(static_cast<size_t>(6) * size * size, alloc);
    const float4* faces[6]{};
    for (uint32_t f = 0; f < 6; ++f)
    {
        float4* dst = unpacked.data() + static_cast<size_t>(f) * size * size;
        faces[f] = dst;
        auto sub = cube.GetSubresource(0, f);
        if (cube.GetFormat() == RHIResourceFormat::R32G32B32A32SignedFloat)
            std::memcpy(dst, sub.data(), sub.size_bytes());
        else if (cube.GetFormat() == RHIResourceFormat::E5B9G9R9Ufloat)
        {
            auto const* packed = reinterpret_cast<const uint32_t*>(sub.data());
            for (size_t i = 0; i < static_cast<size_t>(size) * size; ++i)
                dst[i] = float4(dequantizeRGB9E5(packed[i]), 1.0f);
        }
        else if (cube.GetFormat() == RHIResourceFormat::R16G16B16A16SignedFloat)
        {
            auto const* packed = reinterpret_cast<const uint16_t*>(sub.data());
            for (size_t i = 0; i < static_cast<size_t>(size) * size; ++i)
                dst[i] = {dequantizeFP16(packed[i * 4 + 0]), dequantizeFP16(packed[i * 4 + 1]),
                          dequantizeFP16(packed[i * 4 + 2]), dequantizeFP16(packed[i * 4 + 3])};
        }
        else
            CHECK_MSG(false, "Unsupported cubemap format {} for HDRI export", cube.GetFormat());
    }
    FTexture out(alloc);
    out.Initialize(RHIResourceFormat::R32G32B32A32SignedFloat, RHITextureDimension::E2D, width, height, 1, 1, 1);
    out.bytes.resize(out.GetSize());
    auto* pixels = reinterpret_cast<float4*>(out.bytes.data());
    EnvironmentRows(jobs, "CubeToPano", height, [&](size_t begin, size_t end)
        {
            for (size_t y = begin; y < end; ++y)
            {
                float v = (static_cast<float>(y) + 0.5f) / height;
                for (uint32_t x = 0; x < width; ++x)
                {
                    float u = (static_cast<float>(x) + 0.5f) / width;
                    pixels[y * width + x] = SampleCubeF32Bilinear(faces, size, EquirectUVToDirection({u, v}));
                }
            }
        });
    return out;
}

namespace
{
    float PeakRGB(float3 c) { return max(c.x, max(c.y, c.z)); }

    void PackPanorama(FTexture const& source, FTexture& dst, float scale, JobSystem* jobs)
    {
        uint32_t w = source.GetWidth(), h = source.GetHeight();
        dst.Initialize(RHIResourceFormat::E5B9G9R9Ufloat, RHITextureDimension::E2D, w, h);
        dst.bytes.resize(dst.GetSize());
        auto* packed = reinterpret_cast<uint32_t*>(dst.bytes.data());
        auto const* pixels = reinterpret_cast<float4 const*>(source.GetSubresource(0, 0).data());
        EnvironmentRows(jobs, "PackPanorama", h, [&](size_t begin, size_t end)
        {
            for (size_t i = begin * w; i < end * w; ++i)
                packed[i] = quantizeRGB9E5(float3(pixels[i]) / scale);
        });
    }
}

void PrepareEnvironmentPanorama(FTexture const& source, FEnvironmentLighting& out, JobSystem* jobs, Allocator* alloc)
{
    uint32_t w = source.GetWidth(), h = source.GetHeight();
    auto const* pixels = reinterpret_cast<float4 const*>(source.GetSubresource(0, 0).data());
    struct Row { double r{}, g{}, b{}, weight{}; float peak{}; };
    Vector<Row> rows(h, alloc);
    EnvironmentRows(jobs, "EnvironmentRange", h, [&](size_t begin, size_t end)
    {
        for (size_t y = begin; y < end; ++y)
        {
            auto& row = rows[y];
            for (uint32_t x = 0; x < w; ++x)
            {
                auto c = pixels[y * w + x];
                float v = PeakRGB(c);
                row.peak = max(row.peak, v);
                row.weight += v;
                row.r += c.x;
                row.g += c.y;
                row.b += c.z;
            }
        }
    });
    Row total;
    for (size_t y = 0; y < h; ++y)
    {
        double weight = std::sin(pi<double>() * (y + .5) / h);
        total.peak = max(total.peak, rows[y].peak);
        total.weight += rows[y].weight * weight;
        total.r += rows[y].r * weight;
        total.g += rows[y].g * weight;
        total.b += rows[y].b * weight;
    }
    // Use the same midpoint measure as the importance distribution, even when the CDF is deferred.
    double norm = pi<double>() / (2. * w * h);
    out.averageRadiance = float(total.weight * norm);
    double solidAngleNorm = std::sin(pi<double>() / (2. * h)) / w;
    out.averageColor = {float(total.r * solidAngleNorm), float(total.g * solidAngleNorm), float(total.b * solidAngleNorm)};
    out.radianceScale = 1.f;
    if (std::isfinite(total.peak))
        while (total.peak / out.radianceScale > 65408.f)
            out.radianceScale *= 2.f;
    PackPanorama(source, out.panorama, out.radianceScale, jobs);
}

void PrepareEnvironmentSampling(FTexture const& source, FEnvironmentLighting& out, JobSystem* jobs, Allocator* alloc)
{
    uint32_t width = source.GetWidth(), height = source.GetHeight();
    auto const* panoSrc = reinterpret_cast<float4 const*>(source.GetSubresource(0, 0).data());
    Vector<float> f(width * height, alloc);
    EnvironmentRows(jobs, "EnvLuminance", height,
                    [&](size_t begin, size_t end)
                    {
                        for (size_t y = begin; y < end; ++y)
                        {
                            float v = (static_cast<float>(y) + 0.5f) / height;
                            float sinTheta = std::sin(pi<float>() * v);
                            for (uint32_t x = 0; x < width; ++x)
                            {
                                size_t idx = y * width + x;
                                float4 pixel = panoSrc[idx];
                                float luminance = max(pixel.x, max(pixel.y, pixel.z));
                                f[idx] = luminance * sinTheta;
                            }
                        }
                    });

    PiecewiseConstant2D cdf(f, width, height, alloc);

    auto store = [](FTexture& image, Span<const float> values, uint32_t w, uint32_t h)
    {
        image.Initialize(RHIResourceFormat::R32SignedFloat, RHITextureDimension::E2D, w, h);
        image.bytes.resize(values.size_bytes());
        std::memcpy(image.bytes.data(), values.data(), values.size_bytes());
    };
    store(out.marginal, cdf.mMarginal->mCDF, uint32_t(cdf.mMarginal->mCDF.size()), 1);
    uint32_t conditionalWidth = static_cast<uint32_t>(cdf.mConditional[0]->mCDF.size());
    Vector<float> conditionalCDF(static_cast<size_t>(height) * conditionalWidth, alloc);

    for (uint32_t y = 0; y < height; ++y)
    {
        std::memcpy(conditionalCDF.data() + static_cast<size_t>(y) * conditionalWidth, cdf.mConditional[y]->mCDF.data(),
                    cdf.mConditional[y]->mCDF.size() * sizeof(float));
    }

    store(out.conditional, conditionalCDF, conditionalWidth, height);
}

namespace
{
    // Integrate only the excess over the sky. Directions and areas are spherical, including across the seam.
    FEnvironmentSun FitSun(FTexture const& source, FEnvironmentSunSettings settings, float3 averageColor)
    {
        if (settings.mode == EnvironmentSunMode::Off)
            return {};
        uint32_t w = source.GetWidth(), h = source.GetHeight();
        auto const* pixels = reinterpret_cast<float4 const*>(source.GetSubresource(0, 0).data());
        bool automatic = settings.mode == EnvironmentSunMode::Auto;
        float peak = 0;
        for (size_t i = 0; i < size_t(w) * h; ++i)
            peak = max(peak, PeakRGB(pixels[i]));
        // Auto accepts only a single compact, high-contrast source above the horizon.
        float threshold = automatic ? max(peak * 0.001f, PeakRGB(averageColor) * 2.f) : settings.threshold;
        if (!(peak > threshold && threshold > 0.f && std::isfinite(peak)))
            return {};
        if (automatic)
        {
            // The contrast cut identifies candidate pixels. Keep only the surrounding sky's
            // brightness under them, so a very bright disk leaves no sharp peak in the SH input.
            float skyPeak = 0;
            for (size_t i = 0; i < size_t(w) * h; ++i)
            {
                float v = PeakRGB(pixels[i]);
                if (v <= threshold)
                    skyPeak = max(skyPeak, v);
            }
            threshold = skyPeak;
        }
        double area = 0, r = 0, g = 0, b = 0, squaredDistance = 0;
        float3 moment(0), first(0), offset(0);
        constexpr float3 luma(.2126f, .7152f, .0722f);
        double rowArea = 4. * pi<double>() / w * std::sin(pi<double>() / (2. * h));
        for (uint32_t y = 0; y < h; ++y)
        {
            double omega = rowArea * std::sin(pi<double>() * (y + .5) / h);
            for (uint32_t x = 0; x < w; ++x)
            {
                float3 c(pixels[size_t(y) * w + x]);
                float v = PeakRGB(c);
                if (v <= threshold)
                    continue;
                float3 dir = EquirectUVToDirection({(x + .5f) / w, (y + .5f) / h});
                if (area == 0)
                    first = dir;
                if (dir.y <= 0 || dot(first, dir) < std::cos(radians(6.f)))
                    return {};
                float3 delta = dir - first;
                offset += delta * float(omega);
                squaredDistance += dot(delta, delta) * omega;
                float3 excess = c * (1.f - threshold / v);
                area += omega;
                r += omega * excess.x;
                g += omega * excess.y;
                b += omega * excess.z;
                moment += dir * (dot(excess, luma) * float(omega));
            }
        }
        if (!(area > 0 && dot(moment, moment) > 0))
            return {};
        // Separated peaks can still fit inside the search cone. Compare angular variance
        // with the variance of a filled disk of equal area, allowing for coarse texels.
        double variance = squaredDistance / area - dot(offset, offset) / (area * area);
        if (variance > 4. * area / (2. * pi<double>()))
            return {};
        float diameter = float(4. * std::asin(std::sqrt(area / (4. * pi<double>()))));
        float3 energy{float(r), float(g), float(b)};
        float fraction = dot(energy, luma) / (4.f * pi<float>() * dot(averageColor, luma));
        if (!std::isfinite(fraction) || diameter > radians(6.f) || (automatic && fraction < .1f))
            return {};
        return {-normalize(moment), energy, diameter, threshold, fraction};
    }
}

void PrepareEnvironmentRaster(FTexture const& source, FEnvironmentLighting& out, JobSystem* jobs, Allocator* alloc,
                              FEnvironmentSunSettings settings)
{
    uint32_t width = source.GetWidth(), height = source.GetHeight();
    out.sun = FitSun(source, settings, out.averageColor);
    out.skyAverageRadiance = out.averageRadiance;
    FTexture residual(alloc);
    if (out.sun.diameter > 0)
    {
        residual.Initialize(source.GetFormat(), RHITextureDimension::E2D, width, height);
        residual.bytes.resize(residual.GetSize());
        auto* dst = reinterpret_cast<float4*>(residual.bytes.data());
        auto const* src = reinterpret_cast<float4 const*>(source.GetSubresource(0, 0).data());
        Vector<double> rows(height, alloc);
        float threshold = out.sun.threshold;
        EnvironmentRows(jobs, "EnvironmentSky", height, [&](size_t begin, size_t end)
        {
            for (size_t y = begin; y < end; ++y)
            {
                double sum = 0;
                for (size_t i = y * width; i < (y + 1) * width; ++i)
                {
                    float v = PeakRGB(src[i]);
                    dst[i] = v > threshold ? float4(float3(src[i]) * (threshold / v), 1.f) : src[i];
                    sum += min(v, threshold);
                }
                rows[y] = sum * std::sin(pi<double>() * (y + .5) / height);
            }
        });
        double sum = 0;
        for (double row : rows)
            sum += row;
        out.skyAverageRadiance = float(sum * pi<double>() / (2. * width * height));
        PackPanorama(residual, out.sky, out.radianceScale, jobs);
    }
    uint32_t faceSize = std::clamp(std::bit_ceil(std::max(width / 4u, height / 2u)), 4u, 1024u);
    FTexture sharpCube = SamplePanoramaToCubemap(out.sun.diameter > 0 ? residual : source, faceSize, jobs, alloc);
    PrefilterEnvmapSH9(sharpCube, out.sh, jobs, alloc);
    out.specular = PrefilterEnvmapSpecular(sharpCube, jobs, alloc, out.radianceScale);
}

void PrepareEnvironmentMap(FTexture const& source, FEnvironmentLighting& out, JobSystem* jobs, Allocator* alloc,
                           FEnvironmentSunSettings settings, FEnvironmentProducts products)
{
    out = FEnvironmentLighting(alloc);
    PrepareEnvironmentPanorama(source, out, jobs, alloc);
    if (products.sampling)
        PrepareEnvironmentSampling(source, out, jobs, alloc);
    if (products.raster)
        PrepareEnvironmentRaster(source, out, jobs, alloc, settings);
}
