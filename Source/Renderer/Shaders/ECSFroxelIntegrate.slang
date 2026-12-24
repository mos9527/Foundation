import ICommon;
uniform UBO globalParams;
#include "IFroxelGrid.slang"
[[vk::push_constant]] FroxelPush pc;
Texture3D<float4> fogCells;
Texture2D<float> visibleSlices;
RWTexture3D<float4> fogIntegral;

[shader("compute")]
[numthreads(8,8,1)]
void main(uint2 xy : SV_DispatchThreadID)
{
    uint2 size = uint2(pc.grid.width, pc.grid.height);
    if (any(xy >= size)) return;
    float pathScale = length(GridRay((xy + .5f) / size).axis);
    float4 prefix = float4(0,0,0,1);
    float start = FroxelEdge(pc.grid, 0);
    uint limit = pc.grid.slices;
    if (pc.depthCull) limit = uint(visibleSlices[xy]);
    for (uint i = 0; i < limit; ++i)
    {
        float end = FroxelEdge(pc.grid, i+1);
        uint3 id = uint3(xy,i);
        prefix = AppendFog(prefix, fogCells[id], (end-start) * pathScale);
        fogIntegral[id] = min(prefix, 65504.f);
        start = end;
    }
    for (uint i = limit; i < pc.grid.slices; ++i)
        fogIntegral[uint3(xy, i)] = min(prefix, 65504.f);
}
