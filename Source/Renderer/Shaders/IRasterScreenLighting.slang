import ICommon;
import IFlags;
import IMath;
import IBxDF;
import IRasterScreenIndirect;
import IScreenSpace;
import ITables;


[[vk::push_constant]] RasterScreenSettings pc;
Texture2D<float4> baseSpecular;
Texture2D<float4> sampledDirectDiffuse;
Texture2D<float4> sampledDirectSpecular;

float3 SpecularMaterialFactor(float3 n, float3 v, float3 F0, float roughness)
{
    // Demodulate with the same split-sum GGX response used for raster environment lighting.
    float2 lut = SampleGGXLutE(globalParams.ggxLutEIndex, saturate(dot(n, v)), roughness);
    float3 response = F0 * lut.x + (1 - F0) * lut.y;
    // Bound the divisor for dark metals and smooth surfaces before storing FP16 radiance.
    return lerp(0.02f, 1.0f, response * lerp(0.1f, 1.0f, roughness));
}

float ReflectionBlend(float roughness)
{
    return pc.specularStrength * (1 - smoothstep(max(pc.maxRoughness - 0.1f, 0), pc.maxRoughness, roughness));
}

bool SampleGlossy(uint2 pixel, float3 n, float3 v, float roughness, float3 F0,
                  out float3 direction, out float3 throughput)
{
    quat toLocal = quatRotateToZ(n);
    float3 wo = toLocal.rotate(v);
    PCG rng = PCG(pixel, globalParams.frameNumber, 1u);
    float alpha = max(roughness * roughness, 1e-5f);
    TrowbridgeReitzDistribution ggx = TrowbridgeReitzDistribution(alpha, alpha);
    float3 wm = ggx.EffectivelySmooth() ? float3(0, 0, 1) : ggx.Sample_wm(wo, rng.sample2D());
    float3 wi = reflect(-wo, wm);
    if (wi.z <= 0)
        return false;

    direction = toLocal.conjugate().rotate(wi);
    // Visible-normal GGX sampling gives f * cos / pdf = F * G2 / G1(wo).
    throughput = SchlickFresnel(F0, float3(1), saturate(dot(wo, wm))) * ggx.G(wo, wi) / ggx.G1(wo);
    return true;
}
