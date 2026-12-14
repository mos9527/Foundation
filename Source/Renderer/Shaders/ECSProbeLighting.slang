// Standalone APV diagnostics. Lit views evaluate the same field inside ECSLighting.
import ICommon;
import IFlags;
import IGPUScene;
import IMath;
import IScreenSpace;

uniform UBO globalParams;
Texture2D<float4> RT0;
Texture2D<float4> RT1;
Texture2D<float> depth;
RWTexture2D<float4> ambient;
#include "ProbeLighting.h"

#ifndef PROBE_METRICS
[shader("compute")]
[numthreads(8,8,1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    if (any(pixel >= extent)) return;
    float z = depth[pixel];
    float4 result = float4(float3(display.mode == 6), 1);
    if (z > EPS)
    {
        float3 p = ReconstructScreenPosition(pixel, z, float2(extent), globalParams.inverseViewProj);
        float4 surface = RT1[pixel];
        float3 n = unpackUnitOctahedralSnorm(surface.xy * 2 - 1);
        float2 unused;
        result = EvaluateProbeSurface(p, n, reflect(-SurfaceToCamera(globalParams, p), n), RT0[pixel], surface.z, 1, unused);
    }
    ambient[pixel] = result;
}
#endif
