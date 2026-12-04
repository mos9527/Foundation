#pragma once

#ifdef __cplusplus
#include <cstdint>
#include <Math/Math.hpp>
namespace Postprocess
{
using Foundation::Math::float2;
using Foundation::Math::float3;
#define PP_PUBLIC
#else
#define PP_PUBLIC public
#endif

// Scene-linear adjustments evaluated by the final display shader.
PP_PUBLIC struct UberSettings
{
    PP_PUBLIC float Exposure = 0.f; // EV before grading and the view transform.
    PP_PUBLIC float saturation = 1.f;
    PP_PUBLIC float contrast = 1.f; // Pivot at 18% gray.
    PP_PUBLIC float vignetteIntensity = 0.f;
    PP_PUBLIC float vignetteSmoothness = .65f;
    // Output rows of the combined white balance and channel mixer.
    PP_PUBLIC float3 red = float3(1, 0, 0);
    PP_PUBLIC float3 green = float3(0, 1, 0);
    PP_PUBLIC float3 blue = float3(0, 0, 1);
};

PP_PUBLIC struct BlurPush
{
    PP_PUBLIC float shutterFrames;
    PP_PUBLIC uint32_t maxSamples;
};

PP_PUBLIC struct MeterPush
{
    PP_PUBLIC uint32_t light, focus;
    PP_PUBLIC float2 point;
};

PP_PUBLIC struct CameraMeterReading
{
    PP_PUBLIC float luminance;
    PP_PUBLIC float focus;
    PP_PUBLIC uint32_t bins[64]; // Scene luminance in stops relative to 18% gray, from -12 to +12.
};

#undef PP_PUBLIC
#ifdef __cplusplus
static_assert(sizeof(UberSettings) == 14 * sizeof(float));
static_assert(sizeof(BlurPush) == 8);
static_assert(sizeof(MeterPush) == 16);
}
#endif
