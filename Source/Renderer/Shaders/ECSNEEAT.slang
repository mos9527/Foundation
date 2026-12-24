// R2 tile jitter and neighborhood top-up follow NVIDIA RTXPT's NEE-AT local sampling pass.
// Here each 8x8 tile stores eight weighted light IDs, one per 4x2 stratum.
// https://github.com/NVIDIA-RTX/RTXPT/blob/f08d1c739071e0faad0c7c274d861124c511abab/Rtxpt/Lighting/LightsBaker.cpp#L943-L961
// https://github.com/NVIDIA-RTX/RTXPT/blob/f08d1c739071e0faad0c7c274d861124c511abab/Rtxpt/Lighting/LightsBaker.hlsl#L1534-L1586
// https://github.com/NVIDIA-RTX/RTXPT/blob/f08d1c739071e0faad0c7c274d861124c511abab/Rtxpt/Shaders/PathTracer/Lighting/LightingConfig.h#L25-L43
import IMath;

StructuredBuffer<uint2> observations;
RWStructuredBuffer<uint2> proposals;
struct BuildParams
{
    uint2 extent;
    uint frame;
    uint options;
};
[[vk::push_constant]] BuildParams params;

// Compress each stratum to one ID with its total mass. The next frame
// samples and evaluates the actual stored discrete distribution.
void Gather(int2 p, inout PCG rng, inout uint2 entry)
{
    if (any(uint2(p) >= params.extent)) return;
    uint2 sample = observations[p.y * params.extent.x + p.x];
    float w = asfloat(sample.y);
    if (w <= 0) return;
    float total = asfloat(entry.y) + w;
    if (rng.sample() * total < w) entry.x = sample.x;
    entry.y = asuint(total);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    uint2 grid = (params.extent + 14u) / 8u;
    uint2 tile = uint2(tid.x / 8u, tid.y);
    if (any(tile >= grid)) return;

    // R2 shift shared by the whole frame. Keep it with the history so a
    // paused view and a reprojected lookup always use the producing grid.
    uint2 shift = 0;
    if ((params.options & 1u) != 0)
        shift = uint2(frac(float2(0.754877666f, 0.569840291f) * ((params.frame % 1024u) + 1u)) * 8);
    if (all(tid.xy == 0)) proposals[0] = shift;

    uint lane = tid.x & 7u;
    int2 origin = int2(tile * 8u) - int2(shift);
    int2 stratum = origin + int2((lane & 1u) * 4u, lane & 6u);
    PCG rng = PCG(tid.xy, params.frame, 0xade245u);
    uint2 entry = 0;
    [unroll] for (int i = 0; i < 8; ++i)
        Gather(stratum + int2(i & 3, i >> 2), rng, entry);

    // 64 extra taps per tile, distributed over a 32x32 neighborhood.
    if ((params.options & 2u) != 0)
    {
        for (uint i = 0; i < 8; ++i)
        {
            int2 p = origin + int2(rng.sample2D() * 32) - 12;
            Gather(p, rng, entry);
        }
    }
    proposals[1u + (tile.y * grid.x + tile.x) * 8u + lane] = entry;
}
