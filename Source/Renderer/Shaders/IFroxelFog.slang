Texture3D<float4> fogCells;
Texture3D<float4> fogIntegral;
SamplerState gridSampler;

// Integral texels hold the far-edge prefix. Interpolate in XY only, then
// integrate the last interval to the actual depth of this surface.
float4 FogAtDepth(FroxelGrid grid, float2 uv, float z)
{
    uint i = min(uint(FroxelLayer(grid, z)), grid.slices - 1);
    float start = FroxelEdge(grid, i);
    float ds = max(0, min(z, FroxelEdge(grid, i+1)) - start) * length(GridRay(uv).axis);
    float4 prefix = i == 0 ? float4(0,0,0,1) :
        fogIntegral.SampleLevel(gridSampler, float3(uv, (i - .5f) / grid.slices), 0);
    float4 cell = fogCells.SampleLevel(gridSampler, float3(uv, (i + .5f) / grid.slices), 0);
    return AppendFog(prefix, cell, ds);
}
