import ICommon;
uniform UBO globalParams;
#include "IFogComposite.slang"
Texture2D<float4> layerDiffuse, layerSpecular;

[shader("compute")]
[numthreads(8,8,1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    if (any(pixel >= uint2(globalParams.fbWidth,globalParams.fbHeight))) return;
    float4 ld = layerDiffuse[pixel], ls = layerSpecular[pixel];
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
