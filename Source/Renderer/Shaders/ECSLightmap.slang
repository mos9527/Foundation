// One group per covered lightmap texel. Each submission handles bounded sample ranges.
#include "IPathTracing.slang"
import IScreenSpace;
import ITransmission;

struct LightmapBatch
{
    uint first, count, total, bounces;
    uint mode, indirect, lightBVH, sun;
    uint cacheSlots, origins, offset, minimum;
    float invCellSize, cacheRSE, gatherRSE, absoluteError;
    uint queueBase, queueStride, roundIndex, guideTasks;
    float guideRadius;
};
[[vk::push_constant]] LightmapBatch batch;
StructuredBuffer<uint> contributors;

struct Surface
{
    float3 position;
    uint pixel;
    float3 geometric;
    float3 normal;
};
StructuredBuffer<Surface> surfaces;
RWStructuredBuffer<float4> sums;

RWStructuredBuffer<float4> accumulation;
RWStructuredBuffer<uint> gatherQueue;

#ifdef LIGHTMAP_GUIDE
#include "ILightmapGuide.h"
#endif
#include "IBakeLighting.h"

// One static RGB column and its squared norm. No sky/sun transfer.
uint ColumnCount() { return 1; }
uint StatsCount() { return 1; }
bool BakePRT() { return false; }
#include "IBakeSurfaceCache.h"

float3 CachedSum(uint addr)
{
    return asfloat(uint3(surfaceCache[addr+2], surfaceCache[addr+3], surfaceCache[addr+4]));
}

float3 IncidentRadiance(float3 p, float3 n, float3 d, inout PCG rng, out uint entry, float pdf = .5f / Pi)
{
    float4 escape;
    float3 throughput, solar, modulation;
    float3 L = TraceDiffusePath(p, d, rng, 0, n, escape, throughput, solar, entry, modulation,
                                pdf, batch.indirect != 0);
    if (entry != ~0u)
    {
        if (batch.mode == ProbeTrainMode)
        {
            [unroll] for (uint c = 0; c < 3; ++c) AccumulateValue(entry+2+c, L[c]);
            AccumulateValue(MomentIndex(entry), dot(L,L));
        }
        else L += modulation * CachedSum(entry);
    }
    return L;
}

groupshared float4 samples[4][64];
groupshared uint reused[64];
groupshared uint more;

bool NeedsRefinement(uint n, float4 moments)
{
    float energy = dot(moments.xyz, moments.xyz);
    float variance = max(0.f, n * moments.w - energy);
    float limit = batch.cacheRSE * batch.cacheRSE * energy * (float(n) - 1);
    // Give black cells a bounded chance to discover small emitters.
    return n && (n < 32 || (energy > 0 ? variance > limit : n < 256));
}

// A group owns a single cell for the entire refinement. No global atomics or
// CPU checkpoints are needed. Only the first pass discovers new cells.
void Refine(uint group, uint lane)
{
    uint id = batch.offset + group;
    uint addr = id * CacheStride();
    uint initial = surfaceCache[addr+1];
    uint n = initial;
    float4 moments = float4(CachedSum(addr), asfloat(surfaceCache[MomentIndex(addr)]));
    for (uint first = 0; first < batch.total; first += 64)
    {
        if (!lane)
            more = NeedsRefinement(n, moments);
        GroupMemoryBarrierWithGroupSync();
        if (!more) break;
        float3 p, normal;
        LoadSurfaceOrigin(addr, lane % min(initial, batch.origins), p, normal);
        PCG rng = PCG(uint2(id, 0x39ac731bu), first + lane);
        float3 d = quatRotateToZ(normal).conjugate().rotate(SampleCosineHemisphere(rng.sample2D()));
        uint entry;
        float3 v = IncidentRadiance(p, normal, d, rng, entry);
        samples[0][lane] = float4(v, dot(v,v));
        GroupMemoryBarrierWithGroupSync();
        if (!lane)
        {
            for (uint i = 0; i < 64; ++i) moments += samples[0][i];
            n += 64;
        }
    }
    if (!lane)
    {
        if (n != initial)
        {
            surfaceCache[addr+1] = n;
            [unroll] for (uint c = 0; c < 3; ++c) surfaceCache[addr+2+c] = asuint(moments[c]);
            surfaceCache[MomentIndex(addr)] = asuint(moments.w);
        }
        // Recheck after the last block. Reaching the budget and missing the
        // target are different outcomes, and a black cell has no defined RSE.
        bool measured = dot(moments.xyz, moments.xyz) > 0;
        sums[group] = float4(n - initial, initial, measured, measured && !NeedsRefinement(n, moments));
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    if (batch.mode == ProbeRefineMode)
    {
        Refine(group.x, lane);
        return;
    }
    bool training = batch.mode == ProbeTrainMode;
    bool adaptive = !training && batch.gatherRSE > 0;
    uint task = group.x;
    if (adaptive && batch.first >= batch.minimum)
        task = gatherQueue[batch.queueBase + (batch.roundIndex & 1) * batch.queueStride + group.x];
    Surface s = surfaces[task];
#ifdef LIGHTMAP_GUIDE
    bool blockSampling = true;
    bool guided = !training && batch.first >= 64;
    if (guided) PrepareGuide(task, s, lane);
#else
    bool blockSampling = adaptive || training;
#endif
    if (lane < batch.count)
    {
        uint index = batch.first + lane;
        uint seed = training ? 0x5c31b697u : 0;
        PCG rng = PCG(uint2(s.pixel, seed), index);
        float3 p = OffsetRay(s.position, s.geometric);
        // Adaptive estimates and the guide pilot need whole hemispheres per
        // block. Preserve the original fixed reference sequence otherwise.
        float z = (float(index) + rng.sample()) / float(batch.total);
        float azimuth = rng.sample();
        float density = 1;
        if (blockSampling)
        {
            PCG rotation = PCG(uint2(s.pixel, seed), batch.first, 123);
            z = (float(lane) + rng.sample()) / float(batch.count);
            azimuth = frac(reversebits(lane) * (1.0f / 4294967296.0f) + rotation.sample());
        }
#ifdef LIGHTMAP_GUIDE
        uint bin = 0;
        if (guided) density = SampleGuide(z, azimuth, bin);
#endif
        float phi = (2 * Pi) * azimuth;
        float2 xy = sqrt(saturate(1 - z*z)) * float2(cos(phi), sin(phi));
        float3 d = quatRotateToZ(s.geometric).conjugate().rotate(float3(xy, z));
        uint entry;
        float3 radiance = IncidentRadiance(p, s.geometric, d, rng, entry, density * (.5f / Pi));
        if (!training)
        {
#ifdef LIGHTMAP_GUIDE
            if (!batch.first)
            {
                // Every run of eight lanes covers all eight azimuth bins.
                guide[(lane & ~7u) + uint(azimuth*8)] = dot(radiance, radiance);
            }
#ifdef LIGHTMAP_FEEDBACK
            else if (CollectFeedback()) RecordFeedback(bin, radiance, density);
#endif
#endif
            float3 ray = radiance * ((2 * Pi) / density);
            reused[lane] = entry != ~0u;
            float3 wi = 0, light = 0;
            if (!batch.indirect) light = SampleBakeLight(p, s.geometric, rng, 0, true, wi);
            float3 ref = (ray * saturate(dot(s.normal, d)) + light * saturate(dot(s.normal, wi))) / Pi;
            samples[0][lane] = float4((ray + light) * .2820947918f, 0);
            [unroll] for (uint i = 0; i < 3; ++i)
            {
                uint axis = (i + 1) % 3;
                samples[i+1][lane] = float4((ray*d[axis] + light*wi[axis]) * (.4886025119f * (2.f/3.f)), ref[i]);
            }
        }
    }
    if (training) return;
    GroupMemoryBarrierWithGroupSync();
#ifdef LIGHTMAP_GUIDE
    if (!batch.first) StoreGuide(SnapshotBase(task), lane, 16);
#ifdef LIGHTMAP_FEEDBACK
    else if (CollectFeedback()) FinishFeedback(task, lane);
#endif
#endif
    uint base = task * 9;
    uint count = batch.first + batch.count;
    uint blocks = count / 64;
    // Welford on complete 64-ray block means. Keep the signed SH bands and
    // the cosine reference separate so a stable DC cannot hide a noisy lobe.
    if (lane < 4)
    {
        float4 prev = batch.first ? accumulation[base+lane] : 0;
        float4 block = adaptive ? 0 : prev;
        for (uint i = 0; i < batch.count; ++i) block += samples[lane][i];
        float4 sum = adaptive ? prev + block : block;
        accumulation[base+lane] = sum;
        samples[lane][0] = sum;
        if (adaptive && batch.count == 64)
        {
            float4 m2 = 0;
            if (batch.first)
            {
                float4 delta = block / 64.f - prev / float(batch.first);
                m2 = accumulation[base+4+lane] + delta * delta * (float(blocks-1) / blocks);
            }
            accumulation[base+4+lane] = m2;
            samples[lane][1] = m2;
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (lane) return;
    uint hits = batch.first ? uint(accumulation[base+8].x) : 0;
    for (uint i = 0; i < batch.count; ++i) hits += reused[i];
    bool done = false;
    float errorRatio = -1;
    // Compare GatherStatistics in ECSProbeTrace.slang. Here L0, L1 and the cosine reference must each converge.
    if (adaptive && count >= batch.minimum && blocks >= 4 && batch.count == 64)
    {
        float3 energy = 0, m2 = 0, ref = 0;
        for (uint j = 0; j < 4; ++j)
        {
            float4 v = samples[j][0] / float(count);
            float4 e = samples[j][1] / float(blocks * (blocks-1));
            uint band = min(j, 1u);
            energy[band] += dot(v.xyz, v.xyz);
            m2[band] += dot(e.xyz, e.xyz);
            if (j)
            {
                ref[j-1] = v.w;
                m2.z += e.w;
            }
        }
        energy.z = dot(ref,ref);
        float3 limit = max(batch.absoluteError * batch.absoluteError, batch.gatherRSE * batch.gatherRSE * energy);
        done = all(m2 <= limit);
        if (done || count == batch.total)
        {
            float3 ratio = m2 / max(limit, 1.e-38f);
            errorRatio = sqrt(max(ratio.x, max(ratio.y, ratio.z)));
        }
    }
    if (done || count == batch.total)
    {
        [unroll] for (uint j = 0; j < 4; ++j) sums[task*5+j] = samples[j][0] / float(count);
        sums[task*5+4] = float4(count, hits, done, errorRatio);
    }
    else
    {
        accumulation[base+8] = float4(hits, 0, 0, 0);
        if (adaptive && count >= batch.minimum)
        {
            uint slot;
            InterlockedAdd(gatherQueue[3 * batch.roundIndex], 1u, slot);
            gatherQueue[batch.queueBase + ((batch.roundIndex + 1) & 1) * batch.queueStride + slot] = task;
        }
    }
}
