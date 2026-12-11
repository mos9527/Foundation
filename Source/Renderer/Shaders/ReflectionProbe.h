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
Texture2D<float4> reflectionIrradiance;

float3 LocalReflection(uint2 pixel, float3 p, float3 direction, float3 mirrorDirection,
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
        if (globalParams.reflectionNormalization && probe.maximumGain > 0)
        {
            float4 live = reflectionIrradiance.Load(int3(pixel, 0));
            float basis[9];
            SHEvalBasis9(mirrorDirection, basis);
            float reference = 0;
            [unroll] for (uint k = 0; k < 9; ++k) reference += basis[k] * probe.referenceSH[k];
            float gain = clamp(live.r / max(1e-5f, reference), 0, probe.maximumGain);
            radiance *= lerp(1, gain, live.a * smoothstep(1e-5f, 1e-3f, reference));
        }
        local += remaining * weight * radiance;
        remaining *= 1 - weight;
    }
    return local + remaining * sky;
}
