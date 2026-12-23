#include "FogVolume.h"
import IBindless;
import IGPUScene;

ByteAddressBuffer fogInstances;
SamplerState fogSampler;

GSFogVolume LoadFog(uint index)
{
    return GSLoad<GSFogVolume>(fogInstances, globalParams.volumes.offset + index);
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

    [mutating] bool next(out uint volume, bool cameraRay = false)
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
                if (cameraRay && id < 128)
                {
                    if (!(globalParams.fogViewMask[id / 32] & (1u << (id % 32)))) continue;
                }
                if (id - base < 32) mask |= 1u << (id - base);
                else nextBase = min(nextBase, id);
            }
#else
            uint count = min(32u - base % 32, globalParams.volumes.count - base);
            mask = ~0u >> (32u - count);
            if (cameraRay && base < 128) mask &= globalParams.fogViewMask[base / 32] >> (base % 32);
            nextBase = base + count;
#endif
        }
        volume = base + firstbitlow(mask);
        bool found = mask != 0;
        mask &= mask - 1u;
        return found;
    }
};

// A lone volume needs only the exact box test below. Avoid a TLAS query per light and march step.
FogCandidates FogShadowCandidates(float3 origin, float3 direction, float tMax, uint skipVolume)
{
    FogCandidates candidates = FogCandidates(origin, direction, 0, tMax);
    if (globalParams.volumes.count == 1)
    {
        candidates.mask = skipVolume == 0 ? 0u : 1u;
        candidates.nextBase = 1;
    }
    return candidates;
}

bool FogInterval(GSFogVolume v, float3 origin, float3 dir, inout float t0, inout float t1)
{
    if (v.densityScale <= 0 || v.maxDensity <= 0) return false;
    return IntersectFogBounds(v, origin, dir, t0, t1);
}

float FogDensity(GSFogVolume v, float3 position)
{
    float3 uvw = FogCoordinates(v, float4(position, 1));
    if (any(uvw < 0) || any(uvw >= 1)) return 0;
    float density = gTextures3D[NonUniformResourceIndex(v.densityTexture)].SampleLevel(fogSampler, uvw, 0).r;
    if (v.nextDensityTexture == ~0u || v.frameBlend == 0) return density;
    float next = gTextures3D[NonUniformResourceIndex(v.nextDensityTexture)].SampleLevel(fogSampler, uvw, 0).r;
    return lerp(density, next, v.frameBlend);
}

// Average extinction over the *whole* cell. Sample at the clipped midpoint,
// so that a thin volume crossing only part of an interval still contributes.
float FogCellExtinction(GSFogVolume v, float3 origin, float3 axis, float a, float b, out float3 p)
{
    p = origin;
    float begin = a, end = b;
    if (b <= a || !FogInterval(v, origin, axis, begin, end)) return 0;
    p += axis * (.5f * (begin + end));
    return v.densityScale * FogDensity(v, p) * saturate((end - begin) / (b - a));
}

// Deterministic midpoint attenuation shared by the two realtime integrators.
float MarchFogTransmittance(float3 p, float3 wi, float distance, uint skipVolume)
{
    float opticalDepth = 0;
    uint steps = max(1u, globalParams.fogShadowSteps);
    FogCandidates candidates = FogShadowCandidates(p, wi, distance, skipVolume);
    uint i;
    while (candidates.next(i))
    {
        if (i == skipVolume) continue;
        GSFogVolume v = LoadFog(i);
        float begin = 0, end = distance;
        if (!FogInterval(v, p, wi, begin, end)) continue;
        float ds = (end - begin) / steps;
        for (uint k = 0; k < steps; ++k)
            opticalDepth += v.densityScale * ds * FogDensity(v, p + (begin + (k + 0.5f)*ds)*wi);
    }
    return exp(-opticalDepth);
}

// PBRT 4e, sec. 14.2. Use delta tracking to sample collisions and ratio tracking for transmittance.
// https://pbr-book.org/4ed/Light_Transport_II_Volume_Rendering/Volume_Scattering_Integrators
// A separate PCG stream keeps variable-length null tracking out of the Sobol dimension budget.
float TrackFog(GSFogVolume v, float3 origin, float3 dir, float t0, float t1,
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
        GSFogVolume v = LoadFog(i);
        float begin = tMin, end = tEnd;
        if (!FogInterval(v, origin, dir, begin, end)) continue;
        float t;
        TrackFog(v, origin, dir, begin, end, false, rng, t);
        // Independent collisions race correctly even where instances overlap.
        if (t < end) { selected = i; tEnd = t; }
    }
    return selected;
}

float FogTransmittance(float3 origin, float3 dir, float tMax, uint skipVolume, inout PCG rng)
{
    float tr = 1;
    FogCandidates candidates = FogShadowCandidates(origin, dir, tMax, skipVolume);
    uint i;
    while (tr > 0 && candidates.next(i))
    {
        if (i == skipVolume) continue;
        GSFogVolume v = LoadFog(i);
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
