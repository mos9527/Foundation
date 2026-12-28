import ICommon;
[[SpecializationConstant]] uint grid;
uniform UBO globalParams;
#include "IFogComposite.slang"
Texture2D<float4> layerDiffuse, layerSpecular;
#ifdef OIT_ADDITIVE
Texture2D<float4> layerAdditive;
#endif

#ifdef OIT_REDUCED
SamplerState layerSampler;
#endif

[shader("compute")]
[numthreads(8,8,1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    if (any(pixel >= uint2(globalParams.fbWidth,globalParams.fbHeight))) return;
#ifdef OIT_REDUCED
    float2 uv = (pixel + .5f) / float2(globalParams.fbWidth, globalParams.fbHeight);
    float4 ld = layerDiffuse.SampleLevel(layerSampler, uv, 0);
    float4 ls = layerSpecular.SampleLevel(layerSampler, uv, 0);
#else
    float4 ld = layerDiffuse[pixel], ls = layerSpecular[pixel];
#endif
    float4 d = inputDiffuse[pixel], s = inputSpecular[pixel];
    float tr = saturate(1-ld.a);
    float scale = 1;
    if (grid)
    {
        tr = ls.a >= 32.f ? 0.f : exp(-ls.a);
        scale = ld.a > 0 ? (1-tr)/ld.a : 0;
    }
    float3 color = ld.rgb * scale + tr*d.rgb;
#ifdef OIT_ADDITIVE
#ifdef OIT_REDUCED
    color += layerAdditive.SampleLevel(layerSampler, uv, 0).rgb;
#else
    color += layerAdditive[pixel].rgb;
#endif
#endif
    d.rgb = LimitRasterColor(color,globalParams.rasterPackedHDR);
    s.rgb = LimitRasterColor(ls.rgb * scale + tr*s.rgb,globalParams.rasterPackedHDR);
    diffuse[pixel] = d;
    specular[pixel] = s;
}
