Texture2D<float4> inputDiffuse;
Texture2D<float4> inputSpecular;
Texture2D<float4> filteredDiffuse;
Texture2D<float4> filteredSpecular;
Texture2D<float4> diffuseFactor;
Texture2D<float4> specularFactor;
RWTexture2D<float4> outputDiffuse;
RWTexture2D<float4> outputSpecular;

#ifdef PT_REDUCE_GUIDES
import IFlags;
import IPTLightingGrid;
#include "NRD.hlsli"
[[SpecializationConstant]] uint sampling;
Texture2D<float4> normalRoughness;
Texture2D<float> linearDepth;

// Interpolate incident lighting before restoring the full-resolution material response.
void UpsampleLighting(uint2 pixel, out float3 diffuse, out float3 specular)
{
    uint2 extent;
    filteredDiffuse.GetDimensions(extent.x, extent.y);
    uint2 step = PTLightingStep(PTLightingSampling(sampling));
    uint2 base = pixel / step;
    float2 f = float2(pixel % step) / float2(step);
    float z = linearDepth[pixel];
    float material;
    float4 nr = NRD_FrontEnd_UnpackNormalAndRoughness(normalRoughness[pixel], material);
    diffuse = specular = 0.0f;
    float total = 0.0f;
    for (uint y = 0u; y < step.y; ++y)
    {
        for (uint x = 0u; x < step.x; ++x)
        {
            uint2 tap = min(base + uint2(x, y), extent - 1u);
            float tapZ = linearDepth[tap * step];
            if (tapZ >= kPTDenoisingRange)
                continue;
            float tapMaterial;
            float4 tapNR = NRD_FrontEnd_UnpackNormalAndRoughness(normalRoughness[tap * step], tapMaterial);
            float w = (x == 0u ? 1.0f - f.x : f.x) * (y == 0u ? 1.0f - f.y : f.y);
            w *= float(material == tapMaterial) * pow(saturate(dot(nr.xyz, tapNR.xyz)), 8.0f);
            w /= 1.0f + 64.0f * abs(tapZ - z) / max(z, 1e-5f);
            diffuse += w * filteredDiffuse[tap].rgb;
            specular += w * filteredSpecular[tap].rgb;
            total += w;
        }
    }
    diffuse /= max(total, 1e-8f);
    specular /= max(total, 1e-8f);
}
#endif

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 size;
    outputDiffuse.GetDimensions(size.x, size.y);
    if (any(pixel >= size))
        return;

    float4 factor = diffuseFactor[pixel];
    if (factor.a > 0.0f)
    {
#ifdef PT_REDUCE_GUIDES
        float3 diff, spec;
        UpsampleLighting(pixel, diff, spec);
#else
        float3 diff = filteredDiffuse[pixel].rgb, spec = filteredSpecular[pixel].rgb;
#endif
        outputDiffuse[pixel] = float4(diff * factor.rgb, 1.0f);
        outputSpecular[pixel] = float4(spec * specularFactor[pixel].rgb, 1.0f);
    }
    else
    {
        outputDiffuse[pixel] = inputDiffuse[pixel];
        outputSpecular[pixel] = inputSpecular[pixel];
    }
}
