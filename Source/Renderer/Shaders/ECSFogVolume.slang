import ICommon;
import IGPUScene;
import IMath;
import IScreenSpace;
import IFlags;
import ILight;
import IAnalyticLight;


uniform UBO globalParams;
ByteAddressBuffer lights;
Texture2D<float> sceneDepth;
#ifdef FOG_SCALED
#include "IFogSampling.slang"
RWTexture2D<float4> fogSignal;
#else
#include "IFogComposite.slang"
#endif
#include "IFogLighting.slang"

float4 MarchFog(uint2 pixel, float2 size)
{
    float3 origin = globalParams.camPosition.xyz;
    float3 nearPoint = ReconstructScreenPosition(pixel, 1, size, globalParams.inverseViewProj);
    bool ortho = globalParams.cameraProjection == uint(CameraProjection::Orthographic);
    float3 dir = ortho ? globalParams.camDirection.xyz : normalize(nearPoint - origin);
    if (ortho) origin = nearPoint;
    float z = sceneDepth[pixel];
    float surfaceT = z > 0 ? length(ReconstructScreenPosition(pixel, z, size, globalParams.inverseViewProj) - origin) : INF;
    float begin = surfaceT, end = 0;
    if (surfaceT <= 0) return float4(0, 0, 0, 1);
    uint firstIndex = 0, candidateMask = 0;
    uint nextIndex = globalParams.volumes.count;
    FogCandidates candidates = FogCandidates(origin, dir, 0, surfaceT);
    uint index;
    while (candidates.next(index, true))
    {
        float a = 0, b = surfaceT;
        if (!FogInterval(LoadFog(index), origin, dir, a, b)) continue;
        begin = min(begin, a);
        end = max(end, b);
        if (candidateMask == 0) firstIndex = index;
        if (index - firstIndex < 32) candidateMask |= 1u << (index - firstIndex);
        else nextIndex = min(nextIndex, index);
    }
    if (end <= begin) return float4(0, 0, 0, 1);
    float3 ambient = FogAmbient();
    float tr = 1;
    float3 Lv = 0;
    uint steps = max(1u, globalParams.fogViewSteps);
    float ds = (end - begin) / steps;
    for (uint k = 0; k < steps && tr > 0.002f; ++k)
    {
        float3 p = origin + (begin + (k + 0.5f)*ds)*dir;
        float sigmaT = 0;
        float3 source = 0;
        // Reuse the first batch at every sample. Any overflow comes from the same
        // masked ray query, even when the visible volumes have widely separated IDs.
        FogCandidates contributors = FogCandidates(origin, dir, begin, end);
        contributors.base = firstIndex;
        contributors.mask = candidateMask;
        contributors.nextBase = nextIndex;
        uint i;
        while (contributors.next(i, true))
        {
            GSFogVolume v = LoadFog(i);
            float extinction = v.densityScale * FogDensity(v, p);
            if (extinction <= 0) continue;
            sigmaT += extinction;
            source += extinction * v.emissionColor;
            uint skipVolume = v.selfShadowing != 0 ? ~0u : i;
            source += extinction * v.albedo * IncidentLighting(p, dir, v.anisotropy, ambient, k, pixel, skipVolume);
        }
        if (sigmaT == 0) continue;
        float stepTr = exp(-sigmaT * ds);
        Lv += tr * (1 - stepTr) / sigmaT * source;
        tr *= stepTr;
    }
    return float4(Lv, tr);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 tracePixel : SV_DispatchThreadID)
{
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
#ifdef FOG_SCALED
    uint2 traceExtent;
    fogSignal.GetDimensions(traceExtent.x, traceExtent.y);
    if (any(tracePixel >= traceExtent)) return;
    uint2 pixel = FogSamplePixel(tracePixel, extent, traceExtent);
    fogSignal[tracePixel] = MarchFog(pixel, float2(extent));
#else
    if (any(tracePixel >= extent)) return;
    CompositeFog(tracePixel, MarchFog(tracePixel, float2(extent)));
#endif
}
