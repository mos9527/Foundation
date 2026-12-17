/**
 * @file
 * @brief Box-projected local reflections with optional irradiance normalization.
 * @note References:
 *  - Blender EEVEE light probe spheres, volume ordering and shader selection
 *    - https://docs.blender.org/manual/en/latest/render/eevee/light_probes/sphere.html
 *    - https://github.com/blender/blender/blob/v5.3.0/source/blender/draw/engines/eevee/eevee_lightprobe_sphere.cc#L295-L303
 *    - https://github.com/blender/blender/blob/v5.3.0/source/blender/draw/engines/eevee/shaders/eevee_lightprobe_sphere.bsl.hh#L200-L219
 *  - Ghost of Tsushima, Real-Time Samurai Cinema, on relighting and parallax compensation
 *    - https://advances.realtimerendering.com/s2021/jpatry_advances2021/index.html#/61
 *    - https://advances.realtimerendering.com/s2021/jpatry_advances2021/index.html#/75
 *  - Real-Time Global Illumination Using Precomputed Light Field Probes, a depth-aware alternative
 *    - https://research.nvidia.com/publication/2017-02_real-time-global-illumination-using-precomputed-light-field-probes
 */

import IGPUScene;
import IBindless;

float ReflectionMipFromRoughness(float roughness, uint32_t numMips)
{
    const float kRoughestMip = 1.0f;
    const float kScale = 1.2f;
    float levelFrom1x1 = kRoughestMip - kScale * log2(max(roughness, 0.001f));
    return float(numMips - 1u) - levelFrom1x1;
}

ByteAddressBuffer reflectionProbes;

// Lagarde, Parallax-Corrected Cubemap (2012), and Unity HDRP reflection proxies.
// Project the box exit point back to the capture origin before converting to lat-long UVs.
// https://seblagarde.wordpress.com/2012/09/29/image-based-lighting-approaches-and-parallax-corrected-cubemap/
// https://docs.unity3d.com/Packages/com.unity.render-pipelines.high-definition@17.3/manual/Reflection-Proxy-Volume.html
float3 LocalReflection(float2 live, float3 p, float3 direction, float3 mirrorDirection,
                       float roughness, bool sharp, SamplerState samplerState, float3 sky)
{
    float remaining = 1;
    float3 local = 0;
    for (uint i = 0; i < globalParams.reflectionProbes.count && remaining > 0; ++i)
    {
        GSReflectionProbe probe = GSLoad<GSReflectionProbe>(reflectionProbes, globalParams.reflectionProbes.offset + i);
        float exitDistance = 1e30f, edge = 1e30f;
        [unroll] for (uint axis = 0; axis < 3; ++axis)
        {
            float4 row = probe.worldToBox[axis];
            float x = dot(row, float4(p, 1));
            edge = min(edge, (1 - abs(x)) / max(length(row.xyz), 1e-10f));
            float d = dot(row.xyz, direction);
            if (abs(d) > 1e-10f)
                exitDistance = min(exitDistance, ((d > 0 ? 1 : -1) - x) / d);
        }
        if (edge < 0) continue;
        float weight = probe.blendDistance > 0 ? smoothstep(0, probe.blendDistance, edge) : 1;
        if (weight <= 0) continue;
        float3 ray = p - probe.captureOrigin + direction * exitDistance;
        float2 uv = EnvMapDirToUV(dot(ray, ray) > 1e-12f ? normalize(ray) : direction, 0);
        float mip = sharp ? 0 : ReflectionMipFromRoughness(roughness, probe.mipCount);
        float3 radiance = gTextures2D[NonUniformResourceIndex(probe.texture)].SampleLevel(samplerState, uv, mip).rgb;
        // Compare Unity APV GetReflectionProbeNormalizationFactor. The ratio adjusts intensity
        // while the parallax-corrected lookup above determines the position of reflected features.
        // https://github.com/Unity-Technologies/Graphics/blob/09e812d2cbd497aa507fe67c07319cd9e384388c/Packages/com.unity.render-pipelines.core/Runtime/Lighting/ProbeVolume/ProbeVolume.hlsl#L1000-L1006
        // https://docs.unity3d.com/Packages/com.unity.render-pipelines.high-definition@17.0/manual/probevolumes-concept.html
        if (globalParams.reflectionNormalization && probe.maximumGain > 0)
        {
            float basis[9];
            SHEvalBasis9(mirrorDirection, basis);
            float reference = 0;
            [unroll] for (uint k = 0; k < 9; ++k) reference += basis[k] * probe.referenceSH[k];
            float gain = clamp(live.r / max(1e-5f, reference), 0, probe.maximumGain);
            radiance *= lerp(1, gain, live.y * smoothstep(1e-5f, 1e-3f, reference));
        }
        local += remaining * weight * radiance;
        remaining *= 1 - weight;
    }
    return local + remaining * sky;
}
