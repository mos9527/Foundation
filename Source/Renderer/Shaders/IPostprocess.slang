import ITonemapping;
#include "PostprocessSettings.h"

public typealias PostprocessInfo = UberSettings;

// BT.709/sRGB RGB -> XYZ Y row.
public static const float3 BT709_S = float3(0.212639006f, 0.715168679f, 0.072192315f);

// Luminance-preserving EV exposure. Keeps chroma stable across changes in EV
// without per-channel hue shifts.
public float3 ApplyExposureEV(float3 L, float ev) {
    float Y = max(dot(L, BT709_S), 1e-6f);
    float Yp = Y * exp2(ev);
    return L * (Yp / Y);
}

public float3 ApplyViewLUT(float3 L, Texture3D<float4> viewLut, SamplerState lutSampler) {
    TonemapInfo info;
    ViewLutTonemapper op;
    return op.Perform(info, L, viewLut, lutSampler);
}

public float3 Postprocess(float3 L, PostprocessInfo pp, Texture3D<float4> viewLut, SamplerState lutSampler) {
    return ApplyViewLUT(ApplyExposureEV(L, pp.Exposure), viewLut, lutSampler);
}

public float3 UberPostprocess(float3 L, float2 uv, UberSettings settings,
                              Texture3D<float4> viewLut, SamplerState lutSampler)
{
    if (settings.vignetteIntensity > 0)
    {
        float radius = length(uv * 2 - 1) * .70710678;
        float edge = smoothstep(1 - max(.001, settings.vignetteSmoothness), 1, radius);
        L *= 1 - settings.vignetteIntensity * edge;
    }
    L = ApplyExposureEV(L, settings.Exposure);
    L = float3(dot(settings.red, L), dot(settings.green, L), dot(settings.blue, L));
    if (settings.contrast != 1)
        L = .18 * pow(max(L / .18, 0), settings.contrast);
    if (settings.saturation != 1)
        L = lerp(dot(L, BT709_S).xxx, L, settings.saturation);
    return ApplyViewLUT(L, viewLut, lutSampler);
}
