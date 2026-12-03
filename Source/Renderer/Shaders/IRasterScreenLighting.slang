import ICommon;
import IFlags;
import IMath;
import IBxDF;
import IRTScreenIndirect;
import IScreenSpace;
import ITables;

struct RasterScreenSettings
{
    uint diffuseEnabled;
    uint specularEnabled;
    uint directEnabled;
    float specularStrength;
    float maxRoughness;
    float maxDistance;
    float originBias;
    float depthTolerance;
    float screenFade;
    RasterDiffuseSettings diffuse;
};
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
