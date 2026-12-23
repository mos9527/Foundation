Texture3D<float4> fogIntegral;
SamplerState gridSampler;

// Texel i stores the integral at edge i+1. Clamp-to-edge supplies edge 1
// throughout the first interval, where edge 0 is the identity.
float4 FogAtDepth(FroxelGrid grid, float2 uv, float z)
{
    float layer = FroxelLayer(grid, z);
    float4 fog = fogIntegral.SampleLevel(gridSampler, float3(uv, (layer - .5f) / grid.slices), 0);
    return lerp(float4(0,0,0,1), fog, saturate(layer));
}
