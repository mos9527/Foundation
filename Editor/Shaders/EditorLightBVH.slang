import ILightBVHNode;
import IGPUScene;

import ICommon;
import IFlags;
#include "CameraProjection.h"
#include "DisplayColor.h"
uniform UBO globalParams;
ByteAddressBuffer lightBVHNodes;

Texture2D<float> sceneDepth;

struct VertexOutput
{
    float4 svPosition : SV_Position;
    float4 color : COLOR0;
    float viewDepth : TEXCOORD0;
};

static const float kPi = 3.14159265358979323846f;
// Keep sun cones readable even when the stored angular radius is tiny.
static const float kDistantVizMinHalfAngle = 12.0f * kPi / 180.0f;

uint2 BoxEdge(uint edge)
{
    switch (edge)
    {
    case 0: return uint2(0, 1);
    case 1: return uint2(1, 3);
    case 2: return uint2(3, 2);
    case 3: return uint2(2, 0);
    case 4: return uint2(4, 5);
    case 5: return uint2(5, 7);
    case 6: return uint2(7, 6);
    case 7: return uint2(6, 4);
    case 8: return uint2(0, 4);
    case 9: return uint2(1, 5);
    case 10: return uint2(2, 6);
    default: return uint2(3, 7);
    }
}

float3 BoxVertex(LightBVHNodeAttributes node, uint lane)
{
    if (lane >= 24u)
        return node.origin;
    uint2 edge = BoxEdge(lane >> 1u);
    uint corner = (lane & 1u) != 0u ? edge.y : edge.x;
    float3 signValue = float3(
        (corner & 1u) != 0u ? 1.0f : -1.0f,
        (corner & 2u) != 0u ? 1.0f : -1.0f,
        (corner & 4u) != 0u ? 1.0f : -1.0f);
    return node.origin + signValue * node.extent;
}

float3 SphereWireVertex(float3 axis, float3 tangent, float3 bitangent, float distance, uint lane)
{
    // 0..47: equator (24 segments). 48..63: 4 meridians (apex <-> equator).
    if (lane < 48u)
    {
        uint ringIndex = (lane >> 1u) + (lane & 1u);
        float phi = (2.0f * kPi) * float(ringIndex % 24u) / 24.0f;
        float3 radial = cos(phi) * tangent + sin(phi) * bitangent;
        return globalParams.camPosition.xyz + distance * radial;
    }

    uint meridian = (lane - 48u) >> 2u;
    uint end = (lane - 48u) & 1u;
    float phi = (2.0f * kPi) * float(meridian) / 4.0f;
    float3 radial = cos(phi) * tangent + sin(phi) * bitangent;
    if (((lane - 48u) & 2u) == 0u)
        return end == 0u ? globalParams.camPosition.xyz + distance * axis :
                           globalParams.camPosition.xyz + distance * radial;
    return end == 0u ? globalParams.camPosition.xyz - distance * axis :
                       globalParams.camPosition.xyz + distance * radial;
}

float3 ConeWireVertex(float3 axis, float3 tangent, float3 bitangent, float cosAngle, float distance, uint lane)
{
    float sinAngle = sqrt(max(0.0f, 1.0f - cosAngle * cosAngle));
    uint ringIndex;
    if (lane < 48u)
    {
        uint segment = lane >> 1u;
        ringIndex = segment + (lane & 1u);
    }
    else
    {
        uint ray = (lane - 48u) >> 1u;
        if ((lane & 1u) == 0u)
            return globalParams.camPosition.xyz;
        ringIndex = ray * 3u;
    }

    float phi = (2.0f * kPi) * float(ringIndex % 24u) / 24.0f;
    float3 radial = cos(phi) * tangent + sin(phi) * bitangent;
    return globalParams.camPosition.xyz + distance * (cosAngle * axis + sinAngle * radial);
}

float3 DistantVertex(LightBVHNodeAttributes node, uint lane)
{
    float3 axis = length(node.coneDirection) > 1e-6f ? normalize(node.coneDirection) : float3(0, 0, 1);
    float3 helper = abs(axis.z) < 0.999f ? float3(0, 0, 1) : float3(0, 1, 0);
    float3 tangent = normalize(cross(helper, axis));
    float3 bitangent = cross(axis, tangent);
    float distance = 8.0f;

    bool fullSphere = node.cosConeAngle == -1.0f;
    if (fullSphere)
        return SphereWireVertex(axis, tangent, bitangent, distance, lane);

    float cosAngle = clamp(node.cosConeAngle, -1.0f, 1.0f);
    float vizCos = cos(kDistantVizMinHalfAngle);
    // Wider cone = smaller cos; never let the ring collapse to a point.
    cosAngle = min(cosAngle, vizCos);
    return ConeWireVertex(axis, tangent, bitangent, cosAngle, distance, lane);
}

[shader("vertex")]
VertexOutput vertMain(uint vertexID : SV_VertexID)
{
    uint nodeOffset = vertexID / 64u;
    uint lane = vertexID % 64u;
    uint nodeIndex = globalParams.lightBVHNodes.offset + nodeOffset;
    GSLightBVHNode packedNode = GSLoad<GSLightBVHNode>(lightBVHNodes, nodeIndex);
    LightBVHNodeAttributes node = UnpackLightBVHNode(packedNode);
    bool distant = globalParams.lightBVHDistantNodes.count != 0u &&
        nodeIndex >= globalParams.lightBVHDistantNodes.offset;
    bool leaf = LightBVHNodeIsLeaf(packedNode);
    bool fullSphere = distant && node.cosConeAngle == kLightBVHInvalidCosConeAngle;

    float3 position = distant ? DistantVertex(node, lane) : BoxVertex(node, lane);
    float4 viewPos = mul(globalParams.view, float4(position, 1.0f));
    float4 color = distant
        ? (fullSphere
            ? (leaf ? float4(0.35f, 0.85f, 1.0f, 0.95f) : float4(0.55f, 0.45f, 1.0f, 0.55f))
            : (leaf ? float4(1.0f, 0.85f, 0.2f, 0.95f) : float4(1.0f, 0.55f, 0.15f, 0.55f)))
        : (leaf ? float4(0.2f, 1.0f, 0.35f, 0.8f) : float4(1.0f, 0.65f, 0.15f, 0.35f));
    if (!distant && lane >= 24u)
        color.a = 0.0f;

    VertexOutput output;
    output.svPosition = mul(globalParams.proj, viewPos);
    if (!IsMatrixProjection(globalParams.cameraProjection))
    {
        float aspect = globalParams.fbWidth / globalParams.fbHeight;
        float dist = length(viewPos.xyz);
        float2 ndc = ProjectLensDirection(viewPos.xyz / max(dist, 1e-6f), globalParams.cameraProjection,
                                          globalParams.cameraTanHalfFov, aspect);
        output.svPosition = float4(ndc * dist, globalParams.zNear, dist);
        if (globalParams.cameraProjection == uint32_t(CameraProjection::Panoramic))
        {
            float3 other = distant ? DistantVertex(node, lane ^ 1u) : BoxVertex(node, lane ^ 1u);
            float3 otherDir = mul(globalParams.view, float4(other, 1)).xyz;
            if (abs(ndc.x - atan2(otherDir.x, -otherDir.z) / kPi) > 1.f)
                color.a = 0;
        }
    }
    output.color = color;
    output.viewDepth = -viewPos.z;
    return output;
}

[shader("fragment")]
float4 fragMain(VertexOutput input) : SV_TARGET
{
    float visibility = 1.0f;
    float sceneNdc = sceneDepth.Load(int3(input.svPosition.xy, 0));
    if (IsMatrixProjection(globalParams.cameraProjection) && sceneNdc > 1e-6f)
    {
        float sceneViewDepth = globalParams.cameraProjection == uint32_t(CameraProjection::Orthographic)
            ? (globalParams.proj[2][3] - sceneNdc) / globalParams.proj[2][2] : globalParams.zNear / sceneNdc;
        float delta = input.viewDepth - sceneViewDepth - 0.01f;
        if (delta > 0.0f)
            visibility = 1.0f - smoothstep(0.0f, 0.15f, delta);
    }
    float alpha = input.color.a * lerp(0.28f, 1.0f, visibility);
    return float4(DisplaySRGB(input.color.rgb), alpha);
}
