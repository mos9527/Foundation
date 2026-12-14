#include "RasterColor.h"
[[SpecializationConstant]] uint packedHDR;
Texture2D<float4> source, specular;
struct Params { float threshold; float split; };
[[vk::push_constant]] Params pc;

[shader("fragment")]
float4 fragMain(float4 position : SV_Position) : SV_Target
{
    uint w, h;
    source.GetDimensions(w, h);
    int2 origin = 2 * int2(position.xy);
    float3 sum = 0;
    for (int y = 0; y < 2; ++y)
    for (int x = 0; x < 2; ++x)
    {
        int2 p = min(origin + int2(x, y), int2(w, h) - 1);
        float3 c = source[p].rgb;
        if (pc.split > 0) c += specular[p].rgb;
        float luminance = dot(c, float3(.2126, .7152, .0722));
        sum += c * saturate((luminance - pc.threshold) / max(luminance, 1e-6));
    }
    return float4(LimitRasterColor(.25 * sum, packedHDR), 1);
}
