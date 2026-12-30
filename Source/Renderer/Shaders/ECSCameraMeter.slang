import ICommon;
import IFlags;
import IPostprocess;
import IPTCamera;

uniform UBO globalParams;
Texture2D<float4> diffuse, specular;
Texture2D<float> sceneDepth;
RWStructuredBuffer<CameraMeterReading> readings;

[[vk::push_constant]] MeterPush pc;

// Use the median valid depth around the target to reject sky and isolated silhouettes.
float MeterFocus(int2 extent)
{
    float depths[9];
    int count = 0;
    for (int y = -1; y <= 1; ++y)
    for (int x = -1; x <= 1; ++x)
    {
        float2 uv;
        if (!DisplayToRenderUV(globalParams, saturate(pc.point + float2(x, y) * .005f), uv)) continue;
        int2 p = min(int2(uv * extent), extent - 1);
        float depth = sceneDepth[p];
        if (depth <= 0) continue;
        int i = count;
        while (i > 0)
        {
            if (depths[i - 1] <= depth) break;
            depths[i] = depths[i - 1];
            --i;
        }
        depths[i] = depth;
        ++count;
    }
    if (count == 0) return 0;
    float depth = depths[count / 2];
    return globalParams.cameraProjection == uint(CameraProjection::Orthographic)
        ? (globalParams.proj[2][3] - depth) / globalParams.proj[2][2]
        : globalParams.zNear / depth;
}

groupshared float2 logLuminance[64];
groupshared uint histogram[64];

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 xy : SV_GroupThreadID, uint lane : SV_GroupIndex)
{
    int2 extent = int2(globalParams.fbWidth, globalParams.fbHeight);
    float luminance = 0;
    if (pc.light != 0)
    {
        histogram[lane] = 0;
        GroupMemoryBarrierWithGroupSync();
        // A fixed 64x64 grid keeps cost independent of the viewport resolution.
        float2 sum = 0;
        for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x)
        {
            float2 uv;
            if (!DisplayToRenderUV(globalParams, (xy + float2(x, y) * 8 + .5f) / 64.f, uv)) continue;
            int2 p = min(int2(uv * extent), extent - 1);
            float value = dot(diffuse[p].rgb + specular[p].rgb, BT709_S);
            if (!isfinite(value)) continue;
            float logY = log2(max(value, 1e-6));
            uint bin = uint(clamp((logY - log2(0.18) + 12) * (64.0 / 24.0), 0, 63));
            InterlockedAdd(histogram[bin], 1);
            if (value > 0) sum += float2(logY, 1);
        }
        logLuminance[lane] = sum;
        for (uint stride = 32; stride > 0; stride >>= 1)
        {
            GroupMemoryBarrierWithGroupSync();
            if (lane < stride) logLuminance[lane] += logLuminance[lane + stride];
        }
        if (lane == 0 && logLuminance[0].y > 0)
            luminance = exp2(logLuminance[0].x / logLuminance[0].y);
    }
    readings[0].bins[lane] = pc.light != 0 ? histogram[lane] : 0;
    if (lane == 0)
    {
        readings[0].luminance = luminance;
        readings[0].focus = pc.focus != 0 ? MeterFocus(extent) : 0;
    }
}
