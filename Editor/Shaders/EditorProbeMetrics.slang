#define PROBE_METRICS 1
#include "ECSProbeLighting.slang"
#include "ProbeSurface.h"
#include "ProbeHeat.h"

Texture2D<uint> ids;

float3 PositionAt(int2 pixel, float2 extent)
{
    return ReconstructScreenPosition(uint2(pixel), depth[pixel], extent, globalParams.inverseViewProj);
}

// The cache key uses the oriented geometric normal. Reconstruct it from the
// shorter depth differences to avoid normal maps and most silhouette crossings.
float3 TangentAt(int2 pixel, int2 axis, float3 p, int2 extent, uint instance)
{
    int2 a = clamp(pixel - axis, 0, extent - 1), b = clamp(pixel + axis, 0, extent - 1);
    bool left = any(a != pixel) && ids[a] == instance && depth[a] > EPS;
    bool right = any(b != pixel) && ids[b] == instance && depth[b] > EPS;
    float3 u = left ? p - PositionAt(a, extent) : 0;
    float3 v = right ? PositionAt(b, extent) - p : 0;
    return left && (!right || dot(u,u) < dot(v,v)) ? u : v;
}

float SurfaceMetric(int2 pixel, int2 extent, float3 p)
{
    uint instance = ids[pixel];
    if (instance >= globalParams.instances.count) return -1;
    float3 n = cross(TangentAt(pixel, int2(1,0), p, extent, instance),
                     TangentAt(pixel, int2(0,1), p, extent, instance));
    if (dot(n,n) < 1e-24) return -1;
    n = normalize(n);
    if (dot(n, SurfaceToCamera(globalParams, p)) < 0) n = -n;
    // Small reconstruction errors can flip the quantization of axis-aligned planes.
    n = select(abs(n) < .001, float3(0), n);
    uint2 key = ProbeSurfaceKey(p, n, instance, display.scale);
    for (uint i = 0; i < 8; ++i)
    {
        uint4 cell = measurements.Load4(((key.x+i) & (display.count-1)) * 16);
        if (!cell.x) break;
        if (cell.x != key.y) continue;
        if (display.mode == 12) return asfloat(cell.z);
        return log2(1 + float(display.mode == 11 ? cell.y : cell.w)) / 12;
    }
    return -1;
}

[shader("compute")]
[numthreads(8,8,1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    if (any(pixel >= extent)) return;
    ambient[pixel] = float4(.045,.05,.06,1);
    if (depth[pixel] <= EPS || display.row >= globalParams.probeVolumes.count) return;
    GSProbeVolume v = GSLoad<GSProbeVolume>(volumes, globalParams.probeVolumes.offset + display.row);
    float3 p = PositionAt(pixel, extent);
    float3 gridPosition = ProbeGridPosition(v,p);
    if (any(gridPosition < 0) || any(gridPosition > v.extent)) return;
    float metric;
    if (display.mode >= 11)
        metric = SurfaceMetric(pixel, extent, p);
    else
    {
        float3 n = unpackUnitOctahedralSnorm(RT1[pixel].xy * 2 - 1);
        ProbeBasis basis = {};
        float support;
        float value = SampleVolume(v, gridPosition, p, n, basis, support).lighting.x;
        metric = support > 0 ? value / support : -1;
    }
    ambient[pixel] = float4(ProbeHeat(metric),1);
}
