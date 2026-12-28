#include "IRasterReconstruction.slang"
import IBxDF;
import ITables;
#include "IRasterDirectFactor.slang"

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
        if (all(RenderSize() == GridSize()))
        {
            d = filteredD[pixel];
            s = filteredS[pixel];
        }
        else
        {
            uint2 lo, hi, p0, p1;
            float2 f;
            RasterFilterFootprint(pixel, RenderSize(), GridSize(), lo, hi, p0, p1, f);
            float z = screenHiZ[pixel];
            float2 total = 0;
            [unroll] for (uint i = 0; i < 4; ++i)
            {
                uint2 tap = uint2(i & 1 ? hi.x : lo.x, i & 2 ? hi.y : lo.y);
                uint2 src = uint2(i & 1 ? p1.x : p0.x, i & 2 ? p1.y : p0.y);
                float w = (i & 1 ? f.x : 1-f.x) * (i & 2 ? f.y : 1-f.y);
                if (w <= 0 || instanceID[src] != instanceID[pixel]) continue;
                float dz = abs(screenHiZ[src] - z) / max(z, .001f);
                if (dz > .1f) continue;
                float ndot = saturate(dot(n, unpackUnitOctahedralSnorm(RT1[src].xy * 2 - 1)));
                float dr = RT0[src].a - material.a;
                float2 weights = w * exp2(-32 * dz - (1 - ndot) * float2(16, 32) - float2(0, 64 * dr * dr));
                d += weights.x * filteredD[tap];
                s += weights.y * filteredS[tap];
                total += weights;
            }
            d = total.x > 1e-5f ? d / total.x : 0;
            s = total.y > 1e-5f ? s / total.y : 0;
        }
        float3 F0 = lerp(float3(F0FromIor(1.5f)), material.rgb, packed.z);
        d.rgb *= ScreenDiffuseAlbedo(material, packed);
        s.rgb *= SpecularMaterialFactor(n, v, F0, material.a);
    }
    radianceD[pixel] = min(d, 65504);
    radianceS[pixel] = min(s, 65504);
}
