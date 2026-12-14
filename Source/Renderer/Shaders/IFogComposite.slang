#include "RasterColor.h"
Texture2D<float4> inputDiffuse, inputSpecular;
RWTexture2D<float4> diffuse, specular;

void CompositeFog(uint2 pixel, float4 fog)
{
    float4 d = inputDiffuse[pixel], s = inputSpecular[pixel];
    diffuse[pixel] = float4(LimitRasterColor(fog.rgb + fog.a * d.rgb, globalParams.rasterPackedHDR), d.a);
    specular[pixel] = float4(fog.a * s.rgb, s.a);
}
