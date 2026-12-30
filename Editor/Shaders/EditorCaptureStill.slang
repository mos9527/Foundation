import ICommon;
import IPTCamera;

uniform UBO globalParams;
SamplerState displaySampler;
Texture2D<float4> preview, diffuse, specular;
RWStructuredBuffer<uint> png;
RWStructuredBuffer<float4> hdr;

float3 SampleSceneColor(float2 uv)
{
    return diffuse.SampleLevel(displaySampler, uv, 0).rgb + specular.SampleLevel(displaySampler, uv, 0).rgb;
}
#include "DisplayResolve.h"

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 size, sourceSize;
    preview.GetDimensions(size.x, size.y);
    if (any(pixel >= size)) return;
    diffuse.GetDimensions(sourceSize.x, sourceSize.y);
    uint index = pixel.y * size.x + pixel.x;
    uint4 rgba = uint4(round(saturate(preview[pixel]) * 255.0));
    png[index] = rgba.r | (rgba.g << 8) | (rgba.b << 16) | (rgba.a << 24);
    // HDR exports retain the raw linear AOV sum, with the same framing as the preview.
    float2 uv;
    float3 color = 0;
    float2 displayUV = (float2(pixel) + .5f) / size;
    if (DisplayToRenderUV(globalParams, displayUV, uv))
    {
        uint2 source = min(uint2(uv * sourceSize), sourceSize - 1u);
        if (any(sourceSize > size))
            color = ResolveSceneColor(displayUV, sourceSize, size);
        else if (globalParams.displayProjection == globalParams.cameraProjection)
            color = diffuse[source].rgb + specular[source].rgb;
        else
            color = SampleSceneColor(uv);
    }
    hdr[index] = float4(color, 1);
}
