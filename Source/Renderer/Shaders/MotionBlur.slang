Texture2D<float2> motionVectors, tileMotion;
Texture2D<float> sceneDepth;
Texture2D<uint> sceneID;
Texture2D<float4> diffuse, specular;
RWTexture2D<float4> blurredDiffuse, blurredSpecular;

struct Blur { float shutterFrames; uint maxSamples; };
[[vk::push_constant]] Blur pc;

float2 ExposureSpan(float2 motionPx)
{
    float2 span = motionPx * pc.shutterFrames;
    return span * min(1.0, 32.0 / max(length(span), 1e-5));
}

// Look for a moving silhouette whose swept tile reaches this stationary pixel.
float2 IncomingSpan(int2 pixel, uint2 extent)
{
    int2 tile = pixel / 16;
    int2 last = (int2(extent) - 1) / 16;
    float2 best = 0.0;
    for (int y = max(tile.y - 2, 0); y <= min(tile.y + 2, last.y); ++y)
    for (int x = max(tile.x - 2, 0); x <= min(tile.x + 2, last.x); ++x)
    {
        float2 v = ExposureSpan(tileMotion.Load(int3(x, y, 0)));
        float2 lo = float2(x, y) * 16.0 + min(v, 0.0);
        float2 hi = float2(x, y) * 16.0 + 15.0 + max(v, 0.0);
        if (all(float2(pixel) >= lo) && all(float2(pixel) <= hi) && dot(v, v) > dot(best, best))
            best = v;
    }
    return best;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 extent;
    diffuse.GetDimensions(extent.x, extent.y);
    if (any(pixel >= extent))
        return;
    int3 coord = int3(pixel, 0);
    float4 d = diffuse.Load(coord), s = specular.Load(coord);
    float depth = sceneDepth.Load(coord);
    uint instance = depth > 0.0 ? sceneID.Load(coord) : ~0u;
    float2 own = ExposureSpan(motionVectors.Load(coord) * float2(extent));
    bool moving = dot(own, own) >= 1.0;
    float2 span = moving || pc.shutterFrames <= 0.0 ? own : IncomingSpan(int2(pixel), extent);
    uint taps = uint(clamp(ceil(length(span)), 1.0, float(pc.maxSamples)));
    float3 deltaD = 0.0, deltaS = 0.0;
    for (uint i = 1; i < taps; ++i)
    {
        float t = float(i) / float(taps - 1u);
        int2 tap = clamp(int2(round(float2(pixel) - t * span)), int2(0), int2(extent) - 1);
        int3 tc = int3(tap, 0);
        float tapDepth = sceneDepth.Load(tc);
        uint tapID = tapDepth > 0.0 ? sceneID.Load(tc) : ~0u;
        float tolerance = max(depth * 0.02, 1e-6);
        bool useTap = moving && tapID == instance && abs(tapDepth - depth) <= max(depth * 0.08, 1e-5);
        if (tapID != instance)
        {
            // Reverse Z. An incoming foreground surface can cover the center. A moving
            // center can also reveal the farther surface beyond its leading edge.
            float2 v = ExposureSpan(motionVectors.Load(tc) * float2(extent));
            float error = length(float2(tap) + t * v - float2(pixel));
            bool incoming = dot(v, v) >= 1.0 && error <= max(1.25, t * length(span) * 0.2);
            useTap = (incoming && tapDepth >= depth - tolerance) || (moving && tapDepth < depth - tolerance);
        }
        if (useTap)
        {
            deltaD += diffuse.Load(tc).rgb - d.rgb;
            deltaS += specular.Load(tc).rgb - s.rgb;
        }
    }
    blurredDiffuse[pixel] = float4(d.rgb + deltaD / float(taps), d.a);
    blurredSpecular[pixel] = float4(s.rgb + deltaS / float(taps), s.a);
}
