import ICommon;

uniform UBO globalParams;
Texture2D<float> sourceDepth;
RWTexture2D<float> depthMips[kScreenHiZMipLevels];
[[vk::push_constant]] uint2 sourceExtent;

#define A_GPU
#define A_HLSL
#include "../../RenderUtils/Shaders/ThirdParty/ffx_a.h"

groupshared float intermediateDepth[16][16];

float4 SpdLoadSourceImage(int2 pixel, uint slice)
{
    float distance = asfloat(0x7f800000u);
    if (all(uint2(pixel) < sourceExtent))
    {
        float z = sourceDepth.Load(int3(pixel, 0));
        if (z > 0)
        {
            // Solve clip.z / clip.w for -view.z for both perspective and orthographic cameras.
            float4x4 p = globalParams.proj;
            distance = (p[2][3] - z * p[3][3]) / (p[2][2] - z * p[3][2]);
        }
    }
    depthMips[0][pixel] = distance;
    return distance.xxxx;
}

void SpdStore(int2 pixel, float4 value, uint mip, uint slice)
{
    depthMips[mip + 1][pixel] = value.x;
}

float4 SpdReduce4(float4 a, float4 b, float4 c, float4 d)
{
    return min(min(a, b), min(c, d));
}

float4 SpdLoadIntermediate(uint x, uint y) { return intermediateDepth[x][y].xxxx; }
void SpdStoreIntermediate(uint x, uint y, float4 value) { intermediateDepth[x][y] = value.x; }

// SPD returns after the sixth reduction. Its cross-workgroup callbacks are unused.
float4 SpdLoad(int2 pixel, uint slice) { return 0; }
void SpdIncreaseAtomicCounter(uint slice) {}
uint SpdGetAtomicCounter() { return 0; }
void SpdResetAtomicCounter(uint slice) {}
#include "../../RenderUtils/Shaders/ThirdParty/ffx_spd.h"

[shader("compute")]
[numthreads(256, 1, 1)]
void main(uint2 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    SpdDownsample(group, lane, kScreenHiZMipLevels - 1, 1, 0);
}
