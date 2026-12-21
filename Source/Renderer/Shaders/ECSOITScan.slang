#include "Froxel.h"
[[vk::push_constant]] FroxelGrid grid;
RWStructuredBuffer<uint> opticalDepth;

[shader("compute")]
[numthreads(8,8,1)]
void main(uint2 tile : SV_DispatchThreadID)
{
    if (tile.x >= grid.width || tile.y >= grid.height) return;
    uint prefix = 0;
    for (uint z = 0; z < grid.slices; ++z)
    {
        uint index = (z*grid.height+tile.y)*grid.width+tile.x;
        uint tau = opticalDepth[index];
        // Exclusive Q16 prefix. The high bit records a saturated cell.
        opticalDepth[index] = prefix | (tau == (32u<<16) ? 0x80000000u : 0);
        prefix = min(32u<<16,prefix+tau);
    }
}
