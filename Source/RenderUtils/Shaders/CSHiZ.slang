#include "ComputeParams.h"
[[vk::push_constant]] CSMipGenerationPush pc;
SamplerState srcSampler;
Texture2DArray<float> imgSrc;
RWTexture2DArray<float> imgDst[12];
globallycoherent RWTexture2DArray<float> imgDst6;
globallycoherent RWStructuredBuffer<uint> spdGlobalAtomic;

#define A_GPU
#define A_HLSL
#define SPD_LINEAR_SAMPLER
#include "ThirdParty/ffx_a.h"
groupshared uint counter;
groupshared float intermediate[16][16];

// Mip 0 is padded, never resampled. Keep FP32 throughout: rounding reversed Z up can hide visible geometry.
float4 SpdLoadSourceImage(int2 tex, uint slice)
{
    uint w, h, layers;
    imgSrc.GetDimensions(w, h, layers);
    uint2 size = uint2(w, h);
    uint2 step = 1 + (size - 1) / pc.extents;
    uint2 base = uint2(tex) * step;
    if (any(base >= size)) return 0;
    float z = 1;
    for (uint y = 0; y < step.y; ++y)
        for (uint x = 0; x < step.x; ++x)
        {
            float2 uv = float2(base + 2 * uint2(x,y) + 1) / size;
            z = min(z, imgSrc.SampleLevel(srcSampler, float3(uv, slice), 0));
        }
    return z.xxxx;
}

float4 SpdReduce4(float4 a, float4 b, float4 c, float4 d) { return min(min(a,b), min(c,d)); }
float4 SpdLoadIntermediate(uint x, uint y) { return intermediate[x][y].xxxx; }
void SpdStoreIntermediate(uint x, uint y, float4 v) { intermediate[x][y] = v.x; }

void SpdStore(int2 p, float4 v, uint mip, uint slice)
{
    if (mip >= pc.mips || any(uint2(p) >= max(pc.extents >> (mip + 1), uint2(1)))) return;
    if (mip == 5) imgDst6[uint3(p, slice)] = v.x;
    else imgDst[mip][uint3(p, slice)] = v.x;
}

float4 SpdLoad(int2 p, uint slice)
{
    uint2 size = max(pc.extents >> 6, uint2(1));
    return imgDst6[uint3(min(uint2(p), size - 1), slice)].xxxx;
}
void SpdIncreaseAtomicCounter(uint slice) { InterlockedAdd(spdGlobalAtomic[slice], 1, counter); }
uint SpdGetAtomicCounter() { return counter; }
void SpdResetAtomicCounter(uint slice) { spdGlobalAtomic[slice] = 0; }
#include "ThirdParty/ffx_spd.h"

[shader("compute")]
[numthreads(256,1,1)]
void csMain(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    SpdDownsample(group.xy, lane, pc.mips, pc.numWorkGroups, group.z);
}
