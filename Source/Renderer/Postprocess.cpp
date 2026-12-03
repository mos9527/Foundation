#include "Postprocess.hpp"
#include <algorithm>

namespace Postprocess
{
namespace
{
// Krystek (1985) approximation to the Planckian locus in CIE 1960 UCS.
float2 PlanckianUV(float kelvin)
{
    float t = kelvin, t2 = t * t;
    return {(0.860117757f + 1.54118254e-4f * t + 1.28641212e-7f * t2) /
                (1.f + 8.42420235e-4f * t + 7.08145163e-7f * t2),
            (0.317398726f + 4.22806245e-5f * t + 4.20481691e-8f * t2) /
                (1.f - 2.89741816e-5f * t + 1.61456053e-7f * t2)};
}
} // namespace

mat3 WhiteBalanceMatrix(float kelvin, float tint)
{
    if (kelvin == 6500.f && tint == 0.f)
        return mat3(1.f);

    // GLM matrices take columns. Bradford adapts the source white in cone space.
    static const mat3 xyzToLMS{.8951f, -.7502f, .0389f, .2664f, 1.7135f, -.0685f, -.1614f, .0367f, 1.0296f};
    static const mat3 rgbToXYZ{.4123908f, .2126390f, .0193308f, .3575843f, .7151687f, .1191948f,
                               .1804808f, .0721923f, .9505322f};
    static const mat3 rgbToLMS = xyzToLMS * rgbToXYZ;
    static const mat3 lmsToRGB = inverse(rgbToLMS);
    static const float3 d65LMS = rgbToLMS * float3(1);
    const float2 d65UV{.1978300f, .3122133f};

    kelvin = std::clamp(kelvin, kMinTemperature, kMaxTemperature);
    const float2 locus = PlanckianUV(kelvin);
    const float2 tangent = normalize(locus - PlanckianUV(kelvin - 5.f));
    // Center the locus on D65 at 6500 K. Tint offsets the estimated illuminant
    // perpendicular to the locus, toward green for a magenta correction.
    const float2 uv = d65UV + (locus - PlanckianUV(6500.f)) +
        float2(tangent.y, -tangent.x) * (std::clamp(tint, -100.f, 100.f) * .0001f);
    const float3 whiteXYZ{1.5f * uv.x / uv.y, 1.f, (2.f - .5f * uv.x) / uv.y - 5.f};
    const float3 gain = d65LMS / (xyzToLMS * whiteXYZ);
    mat3 adapted = rgbToLMS;
    for (int i = 0; i < 3; ++i)
        adapted[i] *= gain;
    return lmsToRGB * adapted;
}

RHIResourceFormat GetPostprocessOutputFormat(bool hdr)
{
    return hdr ? RHIResourceFormat::A2B10G10R10Unorm : RHIResourceFormat::R8G8B8A8Unorm;
}

uint32_t ResolvePostprocessViewLutIndex(TextureHandle sdrViewLut, TextureHandle hdrViewLut, bool useHdrViewLut)
{
    TextureHandle const selected = useHdrViewLut ? hdrViewLut : sdrViewLut;
    return selected.IsValid() ? selected.index : UINT32_MAX;
}
} // namespace Postprocess
