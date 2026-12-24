Texture3D<float4> fogIntegral;
SamplerState gridSampler;

// Pair adjacent B-spline weights into hardware linear taps. All four use the pixel's own depth.
float4 CubicFog(float2 uv, float2 size, float w)
{
    float2 p = uv * size - .5f;
    float2 f = frac(p), g = 1 - f;
    float2 w0 = g*g*g / 6;
    float2 w1 = (4 - 6*f*f + 3*f*f*f) / 6;
    float2 w3 = f*f*f / 6;
    float2 left = w0 + w1, right = 1 - left;
    float2 lo = (floor(p) + .5f - w0 / left) / size;
    float2 hi = (floor(p) + 1.5f + w3 / right) / size;
    return lerp(lerp(fogIntegral.SampleLevel(gridSampler, float3(lo, w), 0),
                     fogIntegral.SampleLevel(gridSampler, float3(hi.x, lo.y, w), 0), right.x),
                lerp(fogIntegral.SampleLevel(gridSampler, float3(lo.x, hi.y, w), 0),
                     fogIntegral.SampleLevel(gridSampler, float3(hi, w), 0), right.x), right.y);
}

// Texel i stores the integral at edge i+1. Clamp-to-edge supplies edge 1
// throughout the first interval, where edge 0 is the identity.
float4 FogAtDepth(FroxelGrid grid, float2 uv, float z)
{
    float layer = FroxelLayer(grid, z);
    if (layer <= 0) return float4(0,0,0,1);
    float w = (layer - .5f) / grid.slices;
    float4 fog;
    if (grid.cubic != 0)
        fog = CubicFog(uv, float2(grid.width, grid.height), w);
    else
        fog = fogIntegral.SampleLevel(gridSampler, float3(uv, w), 0);
    return lerp(float4(0,0,0,1), fog, saturate(layer));
}
