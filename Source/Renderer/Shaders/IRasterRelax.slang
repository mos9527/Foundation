import ICommon;
import IFlags;
import IMath;
import IBxDF;
import IRTScreenIndirect;
import IScreenSpace;
#include "NRD.hlsli"

struct RasterRelaxSettings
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
[[vk::push_constant]] RasterRelaxSettings pc;
Texture2D<float4> baseSpecular;
Texture2D<float4> sampledDirectDiffuse;
Texture2D<float4> sampledDirectSpecular;

float3 SpecularMaterialFactor(float3 n, float3 v, float3 F0, float roughness)
{
    float3 diffuseFactor, specularFactor;
    NRD_MaterialFactors(n, v, float3(1), F0, roughness, diffuseFactor, specularFactor);
    return specularFactor;
}

float ReflectionBlend(float roughness)
{
    return pc.specularStrength * (1 - smoothstep(max(pc.maxRoughness - 0.1f, 0), pc.maxRoughness, roughness));
}
