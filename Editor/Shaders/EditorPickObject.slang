import ICommon;
import IFlags;
import IGPUScene;
import IMath;
import IPTCamera;
import IScreenSpace;
#include "FogVolume.h"

uniform UBO globalParams;
Texture2D<uint> ids;
Texture2D<float> sceneDepth;
ByteAddressBuffer volumes;
RWStructuredBuffer<uint> result;
struct Pick { uint2 pixel; uint volumeBounds; };
[[vk::push_constant]] Pick pc;

[shader("compute")]
[numthreads(1,1,1)]
void main()
{
    float depth = sceneDepth[pc.pixel];
    uint surface = ids[pc.pixel];
    result[0] = depth > 0 && surface < globalParams.instances.count ? surface : ~0u;
    if (pc.volumeBounds == 0 || globalParams.volumes.count == 0) return;

    float2 extent = float2(globalParams.fbWidth, globalParams.fbHeight);
    uint projection = globalParams.cameraProjection;
    float3 origin, dir;
    float closest = INF;
    if (IsMatrixProjection(projection))
    {
        origin = ReconstructScreenPosition(pc.pixel, 1, extent, globalParams.inverseViewProj);
        bool ortho = projection == uint(CameraProjection::Orthographic);
        dir = ortho ? globalParams.camDirection.xyz : normalize(origin - globalParams.camPosition.xyz);
        if (depth > 0 || ortho)
            closest = dot(ReconstructScreenPosition(pc.pixel, depth, extent, globalParams.inverseViewProj) - origin, dir);
    }
    else
    {
        dir = PTPrimaryRayDirection(float2(pc.pixel) + 0.5f, extent, globalParams.cameraTanHalfFov,
                                    globalParams.inverseView, projection);
        origin = globalParams.camPosition.xyz + globalParams.zNear * dir;
        if (depth > 0) closest = globalParams.zNear / depth - globalParams.zNear;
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
