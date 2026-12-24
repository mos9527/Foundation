import ICommon;
import IHiZ;
uniform UBO globalParams;
#include "IFroxelGrid.slang"

[[vk::push_constant]] FroxelGrid grid;
Texture2D<float> sourceDepth;
SamplerState depthSampler;
RWTexture2D<float> sliceLimit;

// Invert FroxelUV over the full support of the reconstruction kernel.
float4 ColumnBounds(uint2 xy)
{
    float2 size = float2(grid.width, grid.height);
    float2 center = (xy + .5f) / size + globalParams.rasterJitterNDC * float2(.5f, -.5f);
    float2 radius = (grid.cubic ? 2.f : 1.f) / size;
    return saturate(float4(center - radius, center + radius));
}

void StoreLimit(uint2 xy, float farthest)
{
    float layer = FroxelLayer(grid, FroxelViewDepth(farthest));
    // Keep one extra slice for depth interpolation and reprojection. Reversed-Z sky keeps the whole column.
    sliceLimit[xy] = farthest == 0 ? float(grid.slices) : min(float(grid.slices), ceil(layer) + 1);
}

[shader("compute")]
[numthreads(8,8,1)]
void fromHiZ(uint2 xy : SV_DispatchThreadID)
{
    if (any(xy >= uint2(grid.width, grid.height))) return;
    float z = SampleHiZConservative(sourceDepth, depthSampler, ColumnBounds(xy),
        uint2(globalParams.fbWidth, globalParams.fbHeight), uint2(globalParams.hizWidth, globalParams.hizHeight),
        globalParams.hizLevels);
    StoreLimit(xy, z);
}

groupshared uint minDepth;

[shader("compute")]
[numthreads(8,8,1)]
void fromDepth(uint2 xy : SV_GroupID, uint2 lane : SV_GroupThreadID, uint index : SV_GroupIndex)
{
    if (index == 0) minDepth = asuint(1.f);
    GroupMemoryBarrierWithGroupSync();
    float2 size = float2(globalParams.fbWidth, globalParams.fbHeight);
    float4 rect = ColumnBounds(xy) * size.xyxy;
    uint2 lo = uint2(floor(rect.xy)), hi = uint2(ceil(rect.zw));
    float z = 1;
    for (uint y = lo.y + 2 * lane.y; y < hi.y; y += 16)
        for (uint x = lo.x + 2 * lane.x; x < hi.x; x += 16)
        {
            float4 d = sourceDepth.GatherRed(depthSampler, float2(x + 1, y + 1) / size);
            z = min(z, min(min(d.x, d.y), min(d.z, d.w)));
        }
    z = WaveActiveMin(z);
    if (WaveIsFirstLane()) InterlockedMin(minDepth, asuint(z));
    GroupMemoryBarrierWithGroupSync();
    if (index == 0) StoreLimit(xy, asfloat(minDepth));
}
