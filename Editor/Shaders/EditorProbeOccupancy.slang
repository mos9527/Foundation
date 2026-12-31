import ICommon;
import IFlags;
#include "CameraProjection.h"
#include "DisplayColor.h"
#include "ViewParams.h"

uniform UBO globalParams;
Texture2D<float> sceneDepth;
[[vk::push_constant]] ProbeBlockPush pc;

struct Vertex
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    nointerpolation float4 color : COLOR;
};

[shader("vertex")]
Vertex vertMain(uint id : SV_VertexID, float4 centerScale : POSITION, float4 color : COLOR, uint faces : TEXCOORD0)
{
    static const float2 corners[6] = {float2(-1,-1), float2(1,-1), float2(-1,1),
                                      float2(-1,1), float2(1,-1), float2(1,1)};
    uint face = id / 6;
    Vertex v = {};
    v.position = float4(0, 0, -1, 1);
    if (!(faces & (1u << face))) return v;

    uint axis = face / 2;
    float3 halfEdges[3] = {pc.halfX.xyz, pc.halfY.xyz, pc.halfZ.xyz};
    float3 offset = halfEdges[axis] * (face & 1 ? 1 : -1);
    v.uv = corners[id % 6];
    offset += v.uv.x * halfEdges[(axis + 1) % 3] + v.uv.y * halfEdges[(axis + 2) % 3];
    float3 point = centerScale.xyz + offset * centerScale.w;
    float3 p = mul(globalParams.view, float4(point, 1)).xyz;
    v.position = ProjectOverlayPosition(globalParams, p);
    if (globalParams.cameraProjection == uint(CameraProjection::Panoramic))
    {
        float3 center = mul(globalParams.view, float4(centerScale.xyz, 1)).xyz;
        float4 c = ProjectOverlayPosition(globalParams, center);
        float dx = v.position.x / v.position.w - c.x / c.w;
        if (abs(dx) > 1) v.position.x -= sign(dx) * 2 * v.position.w;
    }
    v.color = float4(color.rgb * (axis == 1 ? 1.0 : axis == 0 ? .84 : .70), color.a);
    return v;
}

[shader("fragment")]
float4 fragMain(Vertex v) : SV_Target
{
    float2 pixels = (1 - abs(v.uv)) / max(fwidth(v.uv), 1e-5);
    float rim = 1 - smoothstep(.25, 1.25, min(pixels.x, pixels.y));
    if (sceneDepth[OverlayDepthPixel(globalParams, v.position.xy, pc.extent)] > v.position.z) discard;
    float3 rgb = lerp(v.color.rgb, 1, .24 * rim);
    return float4(DisplaySRGB(rgb), saturate(v.color.a * (1 + .65 * rim)));
}
