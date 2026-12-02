#include "FogVolume.h"
import IBindless;
import IGPUScene;

ByteAddressBuffer fogInstances;
SamplerState fogSampler;

GSVolume LoadFog(uint index)
{
    return GSLoad<GSVolume>(fogInstances, globalParams.volumes.offset + index);
}

// Finish traversal before sampling density or tracing a shadow ray. A mask deduplicates
// procedural candidates and gives overlapping volumes a deterministic sampling order.
struct FogCandidates
{
    float3 origin, direction;
    float tMin, tMax;
    uint base, mask, nextBase;

    __init(float3 origin, float3 direction, float tMin, float tMax)
    {
        this.origin = origin;
        this.direction = direction;
        this.tMin = tMin;
        this.tMax = tMax;
        base = mask = nextBase = 0;
    }

    [mutating] bool next(out uint volume)
    {
        while (mask == 0 && nextBase < globalParams.volumes.count)
        {
            base = nextBase;
#if FOG_USE_TLAS
            nextBase = globalParams.volumes.count;
            RayDesc ray = {origin, tMin, direction, tMax};
            RayQuery<RAY_FLAG_SKIP_TRIANGLES> q;
            q.TraceRayInline(TLAS, RAY_FLAG_NONE, uint(GSRayMask::Volume), ray);
            while (q.Proceed())
            {
                if (q.CandidateType() != CANDIDATE_PROCEDURAL_PRIMITIVE) continue;
                uint id = q.CandidateInstanceID();
                if (id < base) continue;
                if (id - base < 32) mask |= 1u << (id - base);
                else nextBase = min(nextBase, id);
            }
#else
            uint count = min(32u, globalParams.volumes.count - base);
            mask = ~0u >> (32u - count);
            nextBase = base + count;
#endif
        }
        volume = base + firstbitlow(mask);
        bool found = mask != 0;
        mask &= mask - 1u;
        return found;
    }
};

bool FogInterval(GSVolume v, float3 origin, float3 dir, inout float t0, inout float t1)
{
    if (v.densityScale <= 0 || v.maxDensity <= 0)
        return false;
    for (uint axis = 0; axis < 3; ++axis)
    {
        if (dir[axis] == 0)
        {
            if (origin[axis] < v.boundsMin[axis] || origin[axis] >= v.boundsMax[axis])
                return false;
            continue;
        }
        float a = (v.boundsMin[axis] - origin[axis]) / dir[axis];
        float b = (v.boundsMax[axis] - origin[axis]) / dir[axis];
        t0 = max(t0, min(a, b));
        t1 = min(t1, max(a, b));
    }
    return t1 > t0;
}

float FogDensity(GSVolume v, float3 position)
{
    float3 uvw = (position - v.boundsMin) / (v.boundsMax - v.boundsMin);
    float density = gTextures3D[NonUniformResourceIndex(v.densityTexture)].SampleLevel(fogSampler, uvw, 0).r;
    if (v.nextDensityTexture == ~0u || v.frameBlend == 0) return density;
    float next = gTextures3D[NonUniformResourceIndex(v.nextDensityTexture)].SampleLevel(fogSampler, uvw, 0).r;
    return lerp(density, next, v.frameBlend);
}

// A separate PCG stream keeps variable-length null tracking out of the Sobol dimension budget.
float TrackFog(GSVolume v, float3 origin, float3 dir, float t0, float t1,
               bool transmittanceOnly, inout PCG rng, out float eventT)
{
    float majorant = v.maxDensity * v.densityScale;
    float tr = 1.0f;
    eventT = t1;
    float t = t0;
    while (true)
    {
        t += -log(max(1.0f - rng.sample(), 1e-10f)) / majorant;
        if (t >= t1)
            break;
        float acceptance = saturate(FogDensity(v, origin + t * dir) / v.maxDensity);
        if (transmittanceOnly)
        {
            tr *= 1.0f - acceptance;
            if (tr == 0) break;
        }
        else if (rng.sample() < acceptance)
        {
            eventT = t;
            break;
        }
    }
    return tr;
}

uint SampleFogEvent(float3 origin, float3 dir, float tMin, inout float tEnd, inout PCG rng)
{
    uint selected = ~0u;
    FogCandidates candidates = FogCandidates(origin, dir, tMin, tEnd);
    uint i;
    while (candidates.next(i))
    {
        GSVolume v = LoadFog(i);
        float begin = tMin, end = tEnd;
        if (!FogInterval(v, origin, dir, begin, end)) continue;
        float t;
        TrackFog(v, origin, dir, begin, end, false, rng, t);
        // Independent collisions race correctly even where instances overlap.
        if (t < end) { selected = i; tEnd = t; }
    }
    return selected;
}

float FogTransmittance(float3 origin, float3 dir, float tMax, inout PCG rng)
{
    float tr = 1;
    FogCandidates candidates = FogCandidates(origin, dir, 0, tMax);
    uint i;
    while (tr > 0 && candidates.next(i))
    {
        GSVolume v = LoadFog(i);
        float begin = 0, end = tMax;
        if (!FogInterval(v, origin, dir, begin, end)) continue;
        float unusedT;
        tr *= TrackFog(v, origin, dir, begin, end, true, rng, unusedT);
    }
    return tr;
}

float FogPhase(float cosine, float g)
{
    float d = 1 + g*g - 2*g*cosine;
    return (1 - g*g) / (4 * Pi * d * sqrt(d));
}

float3 SampleFogPhase(float3 forward, float g, float2 u)
{
    float c = 2*u.x - 1;
    if (abs(g) > 0.001f)
    {
        float s = (1 - g*g) / (1 - g + 2*g*u.x);
        c = clamp((1 + g*g - s*s) / (2*g), -1.0f, 1.0f);
    }
    float s = sqrt(max(0.0f, 1 - c*c));
    float3 x, y;
    CoordinateSystem(forward, x, y);
    return normalize(c * forward + s * (cos(2*Pi*u.y)*x + sin(2*Pi*u.y)*y));
}
