import ICommon;
import IGPUScene;
import IMath;
import IFlags;
import ILight;
import IAnalyticLight;

uniform UBO globalParams;
ByteAddressBuffer lights;
#include "IFroxelGrid.slang"
#include "IFogLighting.slang"
#ifdef FOG_PROBES
#include "ProbeLighting.h"
#endif
[[vk::push_constant]] FroxelPush pc;
RWTexture3D<float4> fogCells;

[shader("compute")]
[numthreads(4,4,4)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint3 extent = uint3(pc.grid.width, pc.grid.height, pc.grid.slices);
    if (any(id >= extent)) return;
    float2 uv = (id.xy + .5f) / extent.xy;
    float a = FroxelEdge(pc.grid,id.z), b = FroxelEdge(pc.grid,id.z+1);
    if (pc.slab != 0)
    {
        fogCells[id] = FroxelSlab(id,extent);
        return;
    }

    FroxelRay ray = GridRay(uv);
    float3 dir = normalize(ray.axis);
    uint2 pixel = uint2(uv * float2(globalParams.fbWidth, globalParams.fbHeight));
    float3 ambient = FogAmbient();
    float4 cell = 0;
    float3 diagnostic = 0;
    FogCandidates contributors = FogCandidates(ray.origin, ray.axis, a, b);
    uint i;
    while (contributors.next(i, true))
    {
        GSFogVolume v = LoadFog(i);
        float3 p;
        float sigma = FogCellExtinction(v,ray.origin,ray.axis,a,b,p);
        if (sigma <= 0) continue;
        uint skipVolume = v.selfShadowing != 0 ? ~0u : i;
        float3 direct = IncidentLighting(p, dir, v.anisotropy, float3(0), id.z, pixel, skipVolume);
        float3 indirect = ambient;
#ifdef FOG_PROBES
        indirect = EvaluateProbeFog(p, dir, v.anisotropy, ambient);
#endif
        cell += float4(v.emissionColor + v.albedo * (direct + indirect), 1) * sigma;
        if (pc.display == 10 || pc.display == 11)
            diagnostic += sigma * v.albedo * (pc.display == 10 ? direct : indirect);
    }
    if ((pc.display == 10 || pc.display == 11) && cell.a > 0) cell.rgb = diagnostic / cell.a;
    fogCells[id] = min(cell, 65504.f);
}
