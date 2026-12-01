import ICommon;

uniform UBO globalParams;
Texture2D<float4> currentSpecular, previousSpecular;
Texture2D<float4> currentDiffuse, previousDiffuse;
Texture2D<uint> glassMask, visibleID, previousID;
Texture2D<float> visibleDepth, previousDepth;
Texture2D<float2> surfaceMotion, glassMotionOffset;
RWTexture2D<float4> outputDiffuse, outputSpecular;
RWTexture2D<uint> outputID;
struct Settings { uint historyValid; uint paused; };
[[vk::push_constant]] ConstantBuffer<Settings> settings;

float4 ResolveHistory(Texture2D<float4> current, Texture2D<float4> previous, uint2 p, uint2 extent,
                      float2 previousUV, uint id, float z)
{
    float4 value = current[p];
    if (!(all(previousUV >= 0) && all(previousUV < 1))) return value;
    int2 q = int2(previousUV * float2(extent));
    if (previousID[q] != id || !(abs(previousDepth[q] - z) <= 0.05f * max(z, 1e-6f))) return value;

    float3 lo = value.rgb, hi = value.rgb;
    for (int y = -1; y <= 1; y++)
    for (int x = -1; x <= 1; x++)
    {
        int2 n = clamp(int2(p) + int2(x, y), 0, int2(extent) - 1);
        if (visibleID[n] == id && glassMask[n])
        {
            float3 c = current[n].rgb;
            lo = min(lo, c);
            hi = max(hi, c);
        }
    }
    float4 history = previous[q];
    float samples = min(history.a + 1.0f, 8.0f);
    return float4(lerp(clamp(history.rgb, lo, hi), value.rgb, rcp(samples)), samples);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 p : SV_DispatchThreadID)
{
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    if (any(p >= extent)) return;
    if (settings.paused != 0 && settings.historyValid != 0)
    {
        outputDiffuse[p] = previousDiffuse[p];
        outputSpecular[p] = previousSpecular[p];
        outputID[p] = previousID[p];
        return;
    }
    uint id = glassMask[p] ? visibleID[p] : ~0u;
    outputID[p] = id;
    if (settings.historyValid == 0 || id == ~0u)
    {
        outputDiffuse[p] = currentDiffuse[p];
        outputSpecular[p] = currentSpecular[p];
        return;
    }
    // Diffuse lighting travels with the pane. The reflected or refracted image can move independently.
    float2 surfaceUV = (float2(p) + 0.5f) / float2(extent) + surfaceMotion[p];
    float z = visibleDepth[p];
    outputDiffuse[p] = ResolveHistory(currentDiffuse, previousDiffuse, p, extent, surfaceUV, id, z);
    outputSpecular[p] = ResolveHistory(currentSpecular, previousSpecular, p, extent, surfaceUV + glassMotionOffset[p], id, z);
}
