import ICommon;
#include "ViewParams.h"
#include "DisplayColor.h"

uniform UBO globalParams;
Texture2D<float> sceneDepth;
[[vk::push_constant]] FocusGuidePush guide;

struct Vertex
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float viewZ : TEXCOORD1;
};

[shader("vertex")]
Vertex vertMain(uint id : SV_VertexID)
{
    static const float2 corners[6] = {
        float2(-1,-1), float2(1,-1), float2(-1,1), float2(-1,1), float2(1,-1), float2(1,1)
    };
    float2 uv = corners[id];
    float3 world = guide.centerAndFocus.xyz + uv.x * guide.halfRight.xyz + uv.y * guide.halfUp.xyz;
    float4 view = mul(globalParams.view, float4(world, 1));
    Vertex output;
    output.position = mul(globalParams.proj, view);
    output.uv = uv;
    output.viewZ = -view.z;
    return output;
}

[shader("fragment")]
float4 fragMain(Vertex input) : SV_Target
{
    float2 pixel = max(fwidth(input.uv), 1e-6);
    float2 border = (1.0 - abs(input.uv)) / pixel;
    float2 grid = abs(frac(input.uv * 3.0 + 0.5) - 0.5) / (pixel * 3.0);
    float edge = saturate(1.5 - min(border.x, border.y));
    float lines = saturate(1.0 - min(grid.x, grid.y));

    // Hardware rejects hidden fragments. Fade the visible side in linear view-space metres.
    float depth = sceneDepth.Load(int3(int2(input.position.xy), 0));
    float fadeWidth = max(0.01, 0.025 * guide.centerAndFocus.w);
    float gap = depth > 0 ? globalParams.zNear / depth - input.viewZ : fadeWidth;
    float t = saturate(gap / fadeWidth);
    float contact = 1.0 - smoothstep(0.15, 1.0, t);
    float alpha = (0.065 + lines * 0.23 + edge * 0.48 + contact * 0.35) * smoothstep(0.0, 0.3, t);
    float3 color = lerp(float3(0.15, 0.76, 0.9), float3(0.7, 1.0, 0.87), contact);
    return float4(DisplaySRGB(color), saturate(alpha));
}
