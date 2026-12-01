#pragma once

#ifdef __cplusplus
namespace Postprocess
{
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
};

#undef PP_PUBLIC
#ifdef __cplusplus
static_assert(sizeof(UberSettings) == 5 * sizeof(float));
}
#endif
