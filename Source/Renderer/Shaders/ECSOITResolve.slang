import ICommon;
[[SpecializationConstant]] uint grid;
uniform UBO globalParams;
#include "RasterColor.h"
Texture2D<float4> inputDiffuse, inputSpecular;
Texture2D<float4> layerDiffuse, layerSpecular;
#if defined(OIT_TRANSMISSION) && defined(RASTER_SCENE_COLOR)
// Full-resolution transmission attachments become the output AOVs after this pixel's read.
[[vk::image_format("rgba16f")]] RWTexture2D<float4> diffuse, specular;
#else
RWTexture2D<float4> diffuse, specular;
#ifdef OIT_TRANSMISSION
Texture2D<float4> transmissionDiffuse, transmissionSpecular;
#endif
#endif
#ifdef RASTER_SCENE_COLOR
RWTexture2D<float4> sceneColor;
#endif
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
#ifdef OIT_TRANSMISSION
    // Transmission shades against the opaque scene, then blends before the transparent layer.
#ifdef RASTER_SCENE_COLOR
    float4 td = diffuse[pixel], ts = specular[pixel];
#else
    float4 td = transmissionDiffuse[pixel], ts = transmissionSpecular[pixel];
#endif
    float through = saturate(1 - td.a);
    d.rgb = StoredRadiance(td.rgb + through * d.rgb, globalParams.rasterPackedHDR);
    s.rgb = StoredRadiance(ts.rgb + through * s.rgb, globalParams.rasterPackedHDR);
#endif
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
#ifdef RASTER_SCENE_COLOR
    float3 sum = StoredRadiance(d.rgb, globalParams.rasterPackedHDR) +
                 StoredRadiance(s.rgb, globalParams.rasterPackedHDR);
    sceneColor[pixel] = float4(LimitRasterColor(sum, globalParams.rasterPackedHDR), 1);
#endif
}
