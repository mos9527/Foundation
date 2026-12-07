import ICommon;
#include "IFogComposite.slang"
#include "IFogSampling.slang"

uniform UBO globalParams;
Texture2D<float> sceneDepth;
Texture2D<float4> fogSignal;

float ViewDepth(float z)
{
    float4x4 p = globalParams.proj;
    return (p[2][3] - z * p[3][3]) / (p[2][2] - z * p[3][2]);
}

float4 UpsampleFog(uint2 pixel, uint2 extent)
{
    uint2 traceExtent;
    fogSignal.GetDimensions(traceExtent.x, traceExtent.y);
    // Invert FogSamplePixel to count samples at or before this pixel on each axis.
    uint2 count = (2u * (pixel + 1u) * traceExtent + extent) / (2u * extent);
    uint2 lo = max(count, 1u) - 1u;
    uint2 hi = min(count, traceExtent - 1u);
    uint2 p0 = FogSamplePixel(lo, extent, traceExtent);
    if (all(pixel == p0)) return fogSignal[lo];
    uint2 p1 = FogSamplePixel(hi, extent, traceExtent);
    // Integer pixel spacing can vary across a row or column at fractional scales.
    float2 f = saturate((float2(pixel) - float2(p0)) / float2(max(p1 - p0, 1u)));
    float z = sceneDepth[pixel];
    float viewZ = z > 0 ? ViewDepth(z) : 0;
    float4 sum = 0;
    float total = 0;
    // If no tap matches, prefer the closest shorter march to leaking fog from behind a foreground edge.
    float4 fallback = float4(0, 0, 0, 1);
    float fallbackZ = 2;
    [unroll] for (uint y = 0; y < 2; ++y)
    [unroll] for (uint x = 0; x < 2; ++x)
    {
        float w = (x ? f.x : 1 - f.x) * (y ? f.y : 1 - f.y);
        if (w == 0) continue;
        uint2 tap = uint2(x ? hi.x : lo.x, y ? hi.y : lo.y);
        float tapZ = sceneDepth[uint2(x ? p1.x : p0.x, y ? p1.y : p0.y)];
        float4 fog = fogSignal[tap];
        if (tapZ >= z && tapZ < fallbackZ) // Reversed Z: this ray stopped no farther than our surface.
        {
            fallbackZ = tapZ;
            fallback = fog;
        }
        if ((tapZ == 0) != (z == 0)) continue;
        if (z > 0)
            w *= saturate(1 - 10 * abs(ViewDepth(tapZ) - viewZ) / max(abs(viewZ), 1e-4f));
        if (w == 0) continue;
        sum += w * fog;
        total += w;
    }
    return total > 0 ? sum / total : fallback;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    if (any(pixel >= extent)) return;
    CompositeFog(pixel, UpsampleFog(pixel, extent));
}
