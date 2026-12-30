import ICommon;
import IFlags;
import IGPUScene;
import IMath;
import IPTCamera;
import IScreenSpace;
#include "FogVolume.h"
#include "ViewParams.h"

uniform UBO globalParams;
Texture2D<uint> ids;
Texture2D<float> sceneDepth;
ByteAddressBuffer volumes;
RWStructuredBuffer<uint> result;
[[vk::push_constant]] PickPush pc;

[shader("compute")]
[numthreads(1,1,1)]
void main()
{
    float2 extent = float2(globalParams.fbWidth, globalParams.fbHeight);
    float2 uv;
    if (!DisplayToRenderUV(globalParams, (float2(pc.pixel) + .5f) / extent, uv))
    {
        result[0] = ~0u;
        // The placement reader rejects non-finite points outside the source frustum.
        result[1] = result[2] = result[3] = 0x7fc00000u;
        return;
    }
    uint2 pixel = min(uint2(uv * extent), uint2(extent) - 1u);
    float depth = sceneDepth[pixel];
    uint surface = ids[pixel];
    result[0] = depth > 0 && surface < globalParams.instances.count ? surface : ~0u;
    if (pc.placementDistance <= 0 && (pc.volumeBounds == 0 || globalParams.volumes.count == 0)) return;

    uint projection = globalParams.cameraProjection;
    float3 origin, dir;
    float closest = INF;
    if (IsMatrixProjection(projection))
    {
        origin = ReconstructScreenPosition(pixel, 1, extent, globalParams.inverseViewProj);
        bool ortho = projection == uint(CameraProjection::Orthographic);
        dir = ortho ? globalParams.camDirection.xyz : normalize(origin - globalParams.camPosition.xyz);
        if (depth > 0 || ortho)
            closest = dot(ReconstructScreenPosition(pixel, depth, extent, globalParams.inverseViewProj) - origin, dir);
    }
    else
    {
        dir = PTPrimaryRayDirection(float2(pixel) + 0.5f, extent, globalParams.cameraTanHalfFov,
                                    globalParams.inverseView, projection);
        origin = globalParams.camPosition.xyz + globalParams.zNear * dir;
        if (depth > 0) closest = globalParams.zNear / depth - globalParams.zNear;
    }

    if (pc.placementDistance > 0)
    {
        // Empty space uses the floor grid. Near the horizon use the orbit depth to keep
        // the asset within reach, including in front and side orthographic views.
        if (depth <= 0 || surface >= globalParams.instances.count || !isfinite(closest) || closest < 0)
        {
            float floorT = abs(dir.y) > 1e-5f ? -origin.y / dir.y : -1;
            float fallback = pc.placementDistance;
            if (projection == uint(CameraProjection::Perspective))
                fallback /= max(0.01f, dot(dir, globalParams.camDirection.xyz));
            closest = floorT > 0 && floorT < 8 * fallback ? floorT : fallback;
        }
        uint3 point = asuint(origin + closest * dir);
        result[1] = point.x;
        result[2] = point.y;
        result[3] = point.z;
        return;
    }

    for (uint i = 0; i < globalParams.volumes.count; ++i)
    {
        GSFogVolume box = GSLoad<GSFogVolume>(volumes, globalParams.volumes.offset + i);
        float entry = -INF, exitT = INF;
        if (!IntersectFogBounds(box, origin, dir, entry, exitT)) continue;
        // Inside a box, its exit competes with any geometry visible inside it.
        float hit = entry >= 0 ? entry : exitT;
        if (hit >= 0 && hit < closest)
        {
            closest = hit;
            result[0] = globalParams.instances.count + i;
        }
    }
}
