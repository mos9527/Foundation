// First-segment importance sampling in the receiver's local (z, azimuth)
// square. Each bin covers 2*pi/64 sr. The first full block is uniform and
// contributes to the estimate once, under its original PDF.
#include "IBakeGuide.h"

uint SnapshotBase(uint task) { return batch.queueStride * 9 + task * 16; }
uint GuideBase(uint task) { return batch.queueStride * (9 + 16) + task * 18; }

bool RebuildGuide(uint first)
{
#ifdef LIGHTMAP_FEEDBACK
    if (first == 256 || first == 1024 || first == 4096) return true;
#endif
    return first == 64;
}

#ifdef LIGHTMAP_FEEDBACK
groupshared uint feedback[64];

bool CollectFeedback()
{
    // Stop writing moments as soon as no later block can use them.
    uint last = batch.total > 4096 ? 4096 : (batch.total > 1024 ? 1024 : 256);
    return batch.first < last;
}

void RecordFeedback(uint bin, float3 radiance, float density)
{
    // Estimate the integral of squared radiance over this bin. Density is
    // relative to uniform, so pilot and subsequent blocks have equal weight.
    // Several lanes can land in one bin after warping.
    float value = dot(radiance, radiance) / density;
    if (value == 0) return;
    uint expected = 0;
    for (;;)
    {
        uint old;
        InterlockedCompareExchange(feedback[bin], expected, asuint(asfloat(expected) + value), old);
        if (old == expected) break;
        expected = old;
    }
}

// For iterative updates in a production baker, see Seyb et al., UberBake (2020), sec. 4.2.
// https://www.activision.com/cdn/research/The_design_and_evolution_of_the_UberBake_light_baking_system_FINAL.pdf#page=8
// https://research.activision.com/publications/2020-09/the-design-and-evolution-of-the-uberbake-light-baking-system
void FinishFeedback(uint task, uint lane)
{
    if (lane >= 16) return;
    // At a checkpoint every group reads its neighbors' published moments.
    // Write private sums until the dispatch immediately BEFORE the next
    // checkpoint. The normal accumulation barrier publishes them together.
    uint snapshot = SnapshotBase(task) + lane;
    uint scratch = batch.queueStride * (9 + 16 + 18) + task * 16 + lane;
    uint src = RebuildGuide(batch.first) ? snapshot : scratch;
    uint dst = RebuildGuide(batch.first + 64) ? snapshot : scratch;
    uint i = lane * 4;
    float4 block = asfloat(uint4(feedback[i], feedback[i+1], feedback[i+2], feedback[i+3]));
    accumulation[dst] = accumulation[src] + block;
}
#endif

void StoreGuide(uint base, uint lane, uint vectors)
{
    if (lane < vectors)
    {
        uint i = lane * 4;
        accumulation[base + lane] = float4(guide[i], guide[i+1], guide[i+2], guide[i+3]);
    }
}

// Silvennoinen and Sloan, Ray Guiding for Production Lightmap Baking (2019), secs. 2.2-2.5.
// We pool nearby texels in a fixed 8x8 grid and retain each path with its original PDF.
// https://arisilvennoinen.github.io/Publications/ray_guiding_For_production_lightmap_baking_author_version.pdf
// https://www.activision.com/cdn/research/ray_guiding_for_production_lightmap_baking_final.pptx
void PrepareGuide(uint task, Surface s, uint lane)
{
#ifdef LIGHTMAP_FEEDBACK
    if (CollectFeedback()) feedback[lane] = 0;
#endif
    if (!RebuildGuide(batch.first))
    {
        if (lane < 18)
        {
            float4 v = accumulation[GuideBase(task) + lane];
            [unroll] for (uint i = 0; i < 4; ++i) guide[lane*4+i] = v[i];
        }
        GroupMemoryBarrierWithGroupSync();
        return;
    }

    // Rasterization emits runs of adjacent texels. Pool only nearby, similarly
    // oriented receivers in this run. Retired texels retain their last snapshot
    // and contribute in proportion to the number of paths they published.
    uint first = task & ~31u;
    float weight = 0;
    for (uint i = first; i < min(first + 32, batch.guideTasks); ++i)
    {
        Surface t = surfaces[i];
        float3 delta = t.position - s.position;
        if (dot(t.geometric, s.geometric) > .99f && dot(delta, delta) <= batch.guideRadius * batch.guideRadius)
            weight += accumulation[SnapshotBase(i) + lane/4][lane%4];
    }
    BuildGuide(weight, lane);
    StoreGuide(GuideBase(task), lane, 18);
}

// The explicit emitter sample must use the same competing solid-angle PDF.
float GuidePDF(float3 normal, float3 wi)
{
    float3 d = quatRotateToZ(normal).rotate(wi);
    float azimuth = any(d.xy != 0) ? frac(atan2(d.y, d.x) / (2 * Pi)) : 0;
    return GuideDensity(min(uint(saturate(d.z)*8), 7u), min(uint(azimuth*8), 7u)) * (.5f / Pi);
}
