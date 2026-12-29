#include "IRasterReconstruction.slang"
import IBxDF;
import ITables;
#include "IRasterDirectFactor.slang"
#include "IRasterDirectUpsample.slang"

Texture2D<float4> filteredD, filteredS;
RWTexture2D<float4> radianceD, radianceS;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    if (any(pixel >= RenderSize())) return;
    float4 material = RT0[pixel], packed = RT1[pixel];
    float4 d = 0, s = 0;
    if (depth[pixel] > EPS && !RasterUnlit(packed))
    {
        float3 p = ReconstructScreenPosition(pixel, depth[pixel], float2(RenderSize()), globalParams.inverseViewProj);
        float3 n = unpackUnitOctahedralSnorm(packed.xy * 2 - 1);
        float3 v = SurfaceToCamera(globalParams, p);
        UpsampleDirect(filteredD, filteredS, pixel, RenderSize(), GridSize(), material, packed, n, v, d, s);
    }
    radianceD[pixel] = d;
    radianceS[pixel] = s;
}
