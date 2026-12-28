#include "MaterialBins.h"

StructuredBuffer<uint> counts;
RWStructuredBuffer<uint3> commands;

[shader("compute")]
[numthreads(kRasterProgramCount, 1, 1)]
void main(uint program : SV_GroupIndex)
{
    uint count = counts[program];
    // Vulkan guarantees 65535 groups per dimension. Empty bins issue (0,1,1).
    commands[program] = count <= 65535 ? uint3(count, 1, 1) :
        uint3(kMaterialDispatchWidth, (count + kMaterialDispatchWidth - 1) / kMaterialDispatchWidth, 1);
}
