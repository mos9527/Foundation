import ICommon;
import IMath;
import IFlags;
import IGPUScene;
import IScreenSpace;

uniform UBO globalParams;
[[vk::push_constant]] uint historyValid;
Texture2D<float> depth, currentAO, prevAO;
Texture2D<float4> RT1;
Texture2D<uint> instanceID;
Texture2DArray<uint> prevSurface;
RWTexture2D<float> nextAO;
RWTexture2DArray<uint> nextSurface;

#include "IRasterReprojection.slang"

float GTAOViewDepth(float z, float4x4 proj)
{
    return (proj[2][3] - z * proj[3][3]) / (proj[2][2] - z * proj[3][2]);
}

// Keep the full instance ID. The second word stores positive view Z (FP16),
// a 6+6 bit octahedral normal and four bits of history length.
float2 GatherHistory(float2 center, float expectedDepth, uint id, float3 normal, uint2 size)
{
    // The GTAO grid is anchored at (2*x, 2*y), even for odd frame sizes.
    float2 at = center * .5f;
    int2 lo = int2(floor(at));
    float2 f = frac(at);
    float z = GTAOViewDepth(expectedDepth, globalParams.proj);
    float2 sum = 0;
    float total = 0;
    [unroll] for (uint i = 0; i < 4; ++i)
    {
        int2 tap = lo + int2(i & 1, i >> 1);
        float w = (i & 1 ? f.x : 1 - f.x) * (i & 2 ? f.y : 1 - f.y);
        if (w <= 0 || any(uint2(tap) >= size)) continue;
        if (prevSurface[uint3(tap, 0)] != id) continue;
        uint packed = prevSurface[uint3(tap, 1)];
        float oldZ = f16tof32(packed & 65535);
        if (abs(oldZ - z) > .025f * z) continue;
        float2 oct = float2((packed >> 16) & 63, (packed >> 22) & 63) / 31.5f - 1;
        if (dot(normal, unpackUnitOctahedralSnorm(oct)) < .92f) continue;
        sum += w * float2(prevAO[tap], packed >> 28);
        total += w;
    }
    return total > .05f ? sum / total : 0;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 at : SV_DispatchThreadID)
{
    uint2 size;
    currentAO.GetDimensions(size.x, size.y);
    if (any(at >= size)) return;
    uint2 pixel = at * 2;
    float d = depth[pixel];
    if (d <= EPS)
    {
        nextAO[at] = 1;
        nextSurface[uint3(at, 0)] = ~0u;
        nextSurface[uint3(at, 1)] = 0;
        return;
    }

    uint id = instanceID[pixel];
    float2 oct = RT1[pixel].xy;
    float3 normal = unpackUnitOctahedralSnorm(oct * 2 - 1);
    float z = GTAOViewDepth(d, globalParams.proj);
    float ao = currentAO[at];
    uint age = 1;
    float2 center;
    float expected;
    uint reason;
    if (historyValid && PreviousRasterReceiver(pixel, id, d, center, expected, reason))
    {
        float2 history = GatherHistory(center, expected, id, normal, size);
        if (history.y > 0)
        {
            // Moving occluders can change AO on an otherwise stationary receiver.
            float lo = ao, hi = ao;
            [unroll] for (int y = -1; y <= 1; ++y)
            [unroll] for (int x = -1; x <= 1; ++x)
            {
                int2 tap = int2(at) + int2(x, y);
                if ((x == 0 && y == 0) || any(uint2(tap) >= size)) continue;
                if (instanceID[2 * tap] != id) continue;
                float sampleDepth = depth[2 * tap];
                if (sampleDepth <= EPS || abs(GTAOViewDepth(sampleDepth, globalParams.proj) - z) > .05f * z) continue;
                float sampleAO = currentAO[tap];
                lo = min(lo, sampleAO);
                hi = max(hi, sampleAO);
            }
            age = min(uint(round(history.y)) + 1u, 8u);
            // A narrow fold may have only the center sample. Allow one eighth of the
            // visibility range so a single noisy estimate cannot erase a stable penumbra.
            ao = lerp(clamp(history.x, lo - .125f, hi + .125f), ao, 1.0f / age);
        }
    }
    uint2 n = uint2(round(oct * 63));
    nextAO[at] = ao;
    nextSurface[uint3(at, 0)] = id;
    nextSurface[uint3(at, 1)] = f32tof16(z) | (n.x << 16) | (n.y << 22) | (age << 28);
}
