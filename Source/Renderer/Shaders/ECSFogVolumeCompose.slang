import ICommon;
#include "IFogComposite.slang"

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
    uint2 base = pixel / 2u;
    if (all((pixel & 1u) == 0u)) return fogSignal[base];

    float2 f = float2(pixel & 1u) * 0.5f;
    uint2 last = (extent - 1u) / 2u;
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
        uint2 tap = min(base + uint2(x, y), last);
        float tapZ = sceneDepth[tap * 2u];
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
