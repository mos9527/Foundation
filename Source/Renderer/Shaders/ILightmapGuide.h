// First-segment importance sampling in the receiver's local (z, azimuth)
// square. Each bin covers 2*pi/64 sr. The first full block is uniform and
// contributes to the estimate once, under its original PDF.
groupshared float guide[72]; // Eight conditional CDFs, then the marginal over z.
groupshared float guideFloor;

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
    guide[lane] = weight;
    GroupMemoryBarrierWithGroupSync();

    // Filter the second moment before taking the RMS. Nearby directions
    // may be bright even if this pilot missed the edge of a small source.
    // Azimuth wraps, elevation clamps.
    float moment = 0;
    [unroll] for (int dy = -1; dy <= 1; ++dy)
    {
        int row = clamp(int(lane / 8) + dy, 0, 7) * 8;
        float center = guide[row + lane%8];
        float sides = guide[row + (lane+7)%8] + guide[row + (lane+1)%8];
        moment += (dy == 0 ? 6 : 1) * (6 * center + sides);
    }
    GroupMemoryBarrierWithGroupSync();
    // All bins share the same total path budget and kernel normalization.
    // Both factors cancel when we normalize the distribution.
    guide[lane] = sqrt(moment);
    GroupMemoryBarrierWithGroupSync();
    if (lane < 8)
    {
        float row = 0;
        [unroll] for (uint x = 0; x < 8; ++x) row += guide[lane*8+x];
        guide[64+lane] = row;
    }
    GroupMemoryBarrierWithGroupSync();
    if (!lane)
    {
        float total = 0;
        [unroll] for (uint y = 0; y < 8; ++y) total += guide[64+y];
        // Mix in 25% uniform density. A black neighborhood stays uniform.
        guideFloor = total > 0 ? total / (3 * 64) : 1;
    }
    GroupMemoryBarrierWithGroupSync();
    if (lane < 9)
    {
        float sum = 0;
        float floorMass = lane == 8 ? 8 * guideFloor : guideFloor;
        [unroll] for (uint j = 0; j < 8; ++j)
        {
            sum += guide[lane*8+j] + floorMass;
            guide[lane*8+j] = sum;
        }
        [unroll] for (uint j = 0; j < 7; ++j) guide[lane*8+j] /= sum;
        guide[lane*8+7] = 1;
    }
    GroupMemoryBarrierWithGroupSync();
    StoreGuide(GuideBase(task), lane, 18);
}

float BinStart(uint base, uint bin)
{
    // Keep the index valid even when the compiler flattens the selection.
    return bin ? guide[base + max(bin, 1u) - 1] : 0;
}

float BinMass(uint base, uint bin)
{
    return guide[base+bin] - BinStart(base, bin);
}

// Preserve both stratified coordinates by remapping the residual within
// each CDF interval.
uint WarpAxis(uint base, inout float u)
{
    uint bin = 0;
    [unroll] for (uint step = 4; step; step >>= 1)
        if (u >= guide[base+bin+step-1]) bin += step;
    float lo = BinStart(base, bin);
    u = (bin + (u-lo) / (guide[base+bin]-lo)) * .125f;
    return bin;
}

float GuideDensity(uint row, uint col)
{
    return 64 * BinMass(64, row) * BinMass(row*8, col);
}

float SampleGuide(inout float z, inout float azimuth, out uint bin)
{
    uint row = WarpAxis(64, z);
    uint col = WarpAxis(row*8, azimuth);
    bin = row*8 + col;
    return GuideDensity(row, col);
}

// The explicit emitter sample must use the same competing solid-angle PDF.
float GuidePDF(float3 normal, float3 wi)
{
    float3 d = quatRotateToZ(normal).rotate(wi);
    float azimuth = any(d.xy != 0) ? frac(atan2(d.y, d.x) / (2 * Pi)) : 0;
    return GuideDensity(min(uint(saturate(d.z)*8), 7u), min(uint(azimuth*8), 7u)) * (.5f / Pi);
}
