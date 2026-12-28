import ICommon;
#include "MaterialBins.h"

uniform UBO globalParams;
Texture2D<uint> visibility, writes;
[[vk::image_format("rgba8")]] RWTexture2D<float4> debugOutput;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    if (any(pixel >= uint2(globalParams.fbWidth, globalParams.fbHeight))) return;
    uint data = writes.Load(int3(pixel, 0));
    uint count = data & 65535;
    bool covered = visibility.Load(int3(pixel, 0)) != 0;
    float3 color = 0;
    if (count > 1 || (!covered && count)) color = float3(1, 0, 1);
    else if (covered && !count) color = float3(1, 0, 0);
    else if (covered)
    {
        if (globalParams.visibilityDebug == kMaterialProgramView)
            color = (data >> 16) == kRasterUnlit ? float3(1, .43f, .08f) : float3(.08f, .72f, .92f);
        else color = float3(.08f, .9f, .46f);
    }
    debugOutput[pixel] = float4(color, 1);
}
