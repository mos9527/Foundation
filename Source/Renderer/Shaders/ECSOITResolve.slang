import ICommon;
uniform UBO globalParams;
#include "IFogComposite.slang"
Texture2D<float4> layerDiffuse, layerSpecular;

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
    if (ld.a > 0)
    {
        bool grid = globalParams.rasterTransparency == 2;
        float tr = grid ? (ls.a >= 32.f ? 0.f : exp(-ls.a)) : saturate(1-ld.a);
        float scale = grid ? (1-tr)/ld.a : 1;
        d.rgb = LimitRasterColor(ld.rgb * scale + tr*d.rgb,globalParams.rasterPackedHDR);
        s.rgb = LimitRasterColor(ls.rgb * scale + tr*s.rgb,globalParams.rasterPackedHDR);
    }
    diffuse[pixel] = d;
    specular[pixel] = s;
}
