// First-segment importance sampling in the receiver's local (z, azimuth)
// square. Each bin covers 2*pi/64 sr. The first full block is uniform and
// contributes to the estimate once, under its original PDF.
groupshared float guide[72]; // Eight conditional CDFs, then the marginal over z.
groupshared float guideFloor;

uint PilotBase(uint task) { return batch.queueStride * 9 + task * 16; }
uint GuideBase(uint task) { return batch.queueStride * (9 + 16) + task * 18; }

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
    if (batch.first > 64)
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
    // oriented receivers in this run. Pilot storage stays immutable even when
    // other groups finish their CDFs first or the live queue is reordered.
    uint first = task & ~31u;
    float weight = 0;
    for (uint i = first; i < min(first + 32, batch.guideTasks); ++i)
    {
        Surface t = surfaces[i];
        float3 delta = t.position - s.position;
        if (dot(t.geometric, s.geometric) > .99f && dot(delta, delta) <= batch.guideRadius * batch.guideRadius)
            weight += accumulation[PilotBase(i) + lane/4][lane%4];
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
    // All bins have the same pilot count and kernel normalization. Both
    // factors cancel when we normalize the distribution.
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

float SampleGuide(inout float z, inout float azimuth)
{
    uint row = WarpAxis(64, z);
    uint col = WarpAxis(row*8, azimuth);
    return GuideDensity(row, col);
}

// The explicit emitter sample must use the same competing solid-angle PDF.
float GuidePDF(float3 normal, float3 wi)
{
    float3 d = quatRotateToZ(normal).rotate(wi);
    float azimuth = any(d.xy != 0) ? frac(atan2(d.y, d.x) / (2 * Pi)) : 0;
    return GuideDensity(min(uint(saturate(d.z)*8), 7u), min(uint(azimuth*8), 7u)) * (.5f / Pi);
}
