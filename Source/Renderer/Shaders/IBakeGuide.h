/**
 * @file
 * @brief Shared directional sampling for baked lighting.
 * @note References:
 *  - Vorba et al., On-line Learning of Parametric Mixture Models for Light Transport Simulation (2014)
 *    - https://doi.org/10.1145/2601097.2601203
 *  - Mueller et al., Practical Path Guiding for Efficient Light-Transport Simulation (2017)
 *    - https://tom94.net/data/publications/mueller17practical/mueller17practical-author.pdf
 *  - Path Guiding in Production, SIGGRAPH 2019 course notes
 *    - https://tom94.net/data/courses/vorba19guiding/vorba19guiding.pdf
 *  - Production examples in Blender Cycles and Disney Hyperion
 *    - https://developer.blender.org/docs/release_notes/3.4/cycles/
 *    - https://blog.yiningkarlli.com/2025/08/path-guiding-in-production.html
 */

// Equal-solid-angle (polar cosine, azimuth) square used for both the probe
// sphere and the lightmap hemisphere. Density is relative to uniform.
groupshared float guide[72]; // Eight conditional CDFs, then the marginal over z.
groupshared float guideFloor;

// Rath et al., Variance-Aware Path Guiding (2020), sec. 3. The continuation is stochastic,
// so the target density follows the conditional RMS of the contribution.
// https://graphics.cg.uni-saarland.de/papers/rath-2020-siggraph-guiding-paper.pdf#page=4
// https://graphics.cg.uni-saarland.de/publications/rath-2020-siggraph-guiding.html
// https://doi.org/10.1145/3386569.3392441
// Each lane supplies one bin's accumulated second moment.
void BuildGuide(float weight, uint lane)
{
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
