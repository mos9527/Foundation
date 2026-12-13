import ICommon;
import IFlags;
#include "CameraProjection.h"
#include "ViewParams.h"
#include "DisplayColor.h"

uniform UBO globalParams;
Texture2D<float> sceneDepth;
Texture2D<float4> textures[];
SamplerState atlasSampler;
[[vk::push_constant]] LightGizmoPush pc;

struct Vertex
{
    float4 position : SV_Position;
    float4 color : COLOR;
    float2 uv : TEXCOORD0;
    nointerpolation float2 iconPixel : TEXCOORD1;
    nointerpolation uint icon : TEXCOORD2;
    nointerpolation float wireMode : TEXCOORD4;
    noperspective float edge : TEXCOORD3;
};

float4 Project(float3 view, float2 extent)
{
    if (IsMatrixProjection(globalParams.cameraProjection))
    {
        float4 clip = mul(globalParams.proj, float4(view, 1));
        clip.xy -= globalParams.rasterJitterNDC * clip.w;
        return clip;
    }
    float distance = max(length(view), 1e-6);
    float2 ndc = ProjectLensDirection(view / distance, globalParams.cameraProjection,
                                      globalParams.cameraTanHalfFov, extent.x / extent.y);
    return float4(ndc * distance, globalParams.zNear, distance);
}

[shader("vertex")]
Vertex vertMain(uint id : SV_VertexID, float3 start : POSITION0, float3 end : POSITION1,
                float4 color : COLOR, float4 atlasUV : TEXCOORD0)
{
    static const float2 corners[6] = {float2(0,0), float2(1,0), float2(0,1),
                                      float2(0,1), float2(1,0), float2(1,1)};
    float2 corner = corners[id];
    float2 extent = pc.targetExtent;
    float3 a = mul(globalParams.view, float4(start, 1)).xyz;
    float3 b = mul(globalParams.view, float4(end, 1)).xyz;
    Vertex v = {};
    v.position = float4(0, 0, -1, 1);
    if (IsMatrixProjection(globalParams.cameraProjection))
    {
        float nearZ = -globalParams.zNear;
        if (a.z > nearZ && b.z > nearZ) return v;
        if (a.z > nearZ) a = lerp(a, b, (nearZ - a.z) / (b.z - a.z));
        else if (b.z > nearZ) b = lerp(b, a, (nearZ - b.z) / (a.z - b.z));
    }
    else if (length(a) <= globalParams.zNear || length(b) <= globalParams.zNear)
        return v;

    float4 p = Project(a, extent), q = Project(b, extent);
    float2 ndc = p.xy / p.w;
    float2 delta = q.xy / q.w - ndc;
    if (globalParams.cameraProjection == uint(CameraProjection::Panoramic) && abs(delta.x) > 1) return v;

    v.color = color;
    v.icon = atlasUV.z > 0;
    v.wireMode = atlasUV.z;
    if (v.icon)
    {
        v.position = p;
        v.position.xy += (2 * corner - 1) * float2(1,-1) * (2 * pc.iconRadius / extent) * p.w;
        v.iconPixel = (ndc * float2(.5,-.5) + .5) * extent;
        v.uv = lerp(atlasUV.xy, atlasUV.zw, corner);
    }
    else
    {
        float2 dir = delta * extent;
        float2 normal = float2(-dir.y, dir.x) / max(length(dir), 1e-6);
        v.edge = (2 * corner.y - 1) * (.5 * pc.lineWidth + .5);
        v.position = corner.x == 0 ? p : q;
        v.position.xy += normal * (2 * v.edge / extent) * v.position.w;
    }
    return v;
}

float ViewDepth(float ndc)
{
    return globalParams.cameraProjection == uint(CameraProjection::Orthographic)
        ? (globalParams.proj[2][3] - ndc) / globalParams.proj[2][2] : globalParams.zNear / ndc;
}

[shader("fragment")]
float4 fragMain(Vertex v) : SV_Target
{
    float4 color = v.color;
    if (v.icon)
        color *= textures[pc.atlas].SampleLevel(atlasSampler, v.uv, 0);
    else
        color.a *= min(pc.lineWidth, saturate(.5 * pc.lineWidth + .5 - abs(v.edge)));

    color.rgb = DisplaySRGB(color.rgb);
    if (v.wireMode == -2) return color; // Always-visible Game wire.
    // The whole sprite uses its anchor. Wires use their interpolated depth at each fragment.
    float2 pixel = v.icon ? v.iconPixel : v.position.xy;
    int2 extent = int2(pc.targetExtent);
    pixel += globalParams.rasterJitterNDC * float2(0.5, -0.5) * extent;
    if (all(pixel >= 0) && all(pixel < extent))
    {
        float depth = sceneDepth.Load(int3(int2(pixel), 0));
        if (depth > 0 && v.position.z > 0)
        {
            float behind = ViewDepth(v.position.z) - ViewDepth(depth);
            if (v.wireMode == -1 && behind > 0.01) discard;
            color.a *= lerp(1.0, 0.28, smoothstep(0.01, 0.16, behind));
        }
    }
    return color;
}
