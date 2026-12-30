import ICommon;
import IGPUScene;
import IMath;
import IFlags;
import ILight;
import IAnalyticLight;

[[SpecializationConstant]] uint fogLightMode;
uniform UBO globalParams;
ByteAddressBuffer lights;
#ifdef FOG_LIGHT_BVH
#define gLights lights
#define LIGHT_BVH_ANALYTIC_ONLY
#include "ILightBVH.slang"
#undef gLights
#endif
#include "IFroxelGrid.slang"
#include "IFogLighting.slang"
#include "IFroxelTemporal.slang"
#ifdef FOG_PROBES
#include "ProbeLighting.h"
#endif

float4 LightCell(uint3 id, FroxelRay center, float a, float b, uint index)
{
    FroxelLightSample sample = LightSampleInFroxel(id.xy, index);
    uint step = id.z;
    if (pc.missSamples != 0) step += (globalParams.frameNumber + 3 - index) & 1023;
    RasterFogLights mode = RasterFogLights(fogLightMode);
    // Scramble a golden-ratio sequence per cell. Miss samples use preceding
    // frames, just like the position jitter, independently of the emitter UV.
    float localU = 0;
    if (mode == RasterFogLights::SampleOneLocal)
        localU = uintToFloat(hash(id) + (globalParams.frameNumber - index) * 0x9e3779b9u);
    float3 ambient = FogAmbient();
    float4 cell = 0;
    FogCandidates contributors = FogCandidates(center.origin, center.axis, a, b);
    uint i;
    while (contributors.next(i, true))
    {
        GSFogVolume v = LoadFog(i);
        float3 p;
        float sigma = FogCellExtinction(v, center.origin, center.axis, a, b, p);
        if (sigma <= 0) continue;
        p = sample.Position(v, a, b, p);
        uint skipVolume = v.selfShadowing != 0 ? ~0u : i;
        float3 direct = IncidentLighting(p, sample.direction, v.anisotropy, float3(0), step, sample.pixel,
                                         skipVolume, mode, localU);
        float3 indirect = ambient;
#ifdef FOG_PROBES
        indirect = EvaluateProbeFog(p, sample.direction, v.anisotropy, ambient);
#endif
        float3 source = v.emissionColor + v.albedo * (direct + indirect);
        if (pc.field.display == 10) source = v.albedo * direct;
        if (pc.field.display == 11) source = v.albedo * indirect;
        cell += float4(source, 1) * sigma;
    }
    return cell;
}

// Keep neighboring lanes on one depth slice so fog and history branches stay coherent.
[shader("compute")]
[numthreads(8,4,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    FroxelGrid grid = pc.field.grid;
    uint3 extent = uint3(grid.width, grid.height, grid.slices);
    if (any(id >= extent)) return;
    if (pc.field.slab != 0)
    {
        fogCells[id] = FroxelSlab(id, extent);
        return;
    }
    if (FroxelOccluded(id))
    {
        fogCells[id] = 0;
        return;
    }

    FroxelRay center = GridRay((id.xy + .5f) / extent.xy);
    float a = FroxelEdge(grid, id.z), b = FroxelEdge(grid, id.z + 1);
    float4 cell = LightCell(id, center, a, b, 0);
    float3 uvw;
    float4 prior;
    bool valid = ReprojectFroxel(center, id.z, cell.a, uvw, prior);
    if (cell.a > 0 && !valid && pc.missSamples > 1)
    {
        for (uint i = 1; i < pc.missSamples; ++i)
            cell.rgb += LightCell(id, center, a, b, i).rgb;
        cell.rgb /= pc.missSamples;
    }
    fogCells[id] = ResolveFroxelSource(cell, valid, prior);
}
