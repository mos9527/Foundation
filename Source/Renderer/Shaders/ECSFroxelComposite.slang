import ICommon;
uniform UBO globalParams;
#include "IFroxelGrid.slang"
#include "IFroxelFog.slang"
#include "IFogComposite.slang"
[[vk::push_constant]] FroxelPush pc;
Texture3D<float4> fogCells; // Diagnostic slices only.
Texture2D<float> sceneDepth;

float3 InspectGrid(float2 uv, float z)
{
    uint3 extent = uint3(pc.grid.width, pc.grid.height, pc.grid.slices);
    uint3 id = uint3(saturate(uv) * extent.xy, pc.slice);
    if (pc.display == 2) id.yz = uint2(extent.y / 2, saturate(uv.y) * extent.z);
    if (pc.display == 7 || pc.display == 8) id.z = uint(FroxelLayer(pc.grid,z));
    id = min(id, extent-1);
    float4 cell = fogCells[id], prefix = fogIntegral[id];
    float ds = FroxelEdge(pc.grid,id.z+1) - FroxelEdge(pc.grid,id.z);
    if (!all(isfinite(cell)) || !all(isfinite(prefix)) || prefix.a < 0 || prefix.a > 1)
        return float3(1,0,1);
    switch (pc.display)
    {
    case 1: return cell.rgb;
    case 2: return cell.a;
    case 3: return cell.a > 0 ? 1.f : 0.f;
    case 4: return cell.a * ds * length(GridRay((id.xy + .5f) / extent.xy).axis);
    case 5: return prefix.a;
    case 6: return prefix.rgb;
    case 7: return float(id.z + 1) / extent.z;
    case 8: return ds;
    default: return pc.display >= 10 ? cell.rgb : float3(0);
    }
}

[shader("compute")]
[numthreads(8,8,1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    if (any(pixel >= uint2(globalParams.fbWidth, globalParams.fbHeight))) return;
    float2 uv = FroxelUV(pixel + .5f);
    float z = FroxelViewDepth(sceneDepth[pixel]);
    if (pc.slab != 0 && pc.display == ~0u)
    {
        // Offscreen analytic test. Sweep from the first edge through the
        // far boundary, including half intervals, in a single readback.
        float x = pixel.x / (globalParams.fbWidth-1) * pc.grid.slices;
        uint i = min(uint(x), pc.grid.slices-1);
        float d = lerp(FroxelEdge(pc.grid,i), FroxelEdge(pc.grid,i+1), x-i);
        float4x4 p = globalParams.proj;
        float depth = (p[2][3] - d*p[2][2]) / max(p[3][3] - d*p[3][2],1e-8f);
        diffuse[pixel] = FogAtDepth(pc.grid, uv, d == 0 ? 0 : FroxelViewDepth(depth));
        specular[pixel] = 0;
    }
    else if (pc.display == 0)
        CompositeFog(pixel, FogAtDepth(pc.grid, uv, z));
    else
    {
        diffuse[pixel] = float4(InspectGrid(uv, z), 1);
        specular[pixel] = 0;
    }
}
