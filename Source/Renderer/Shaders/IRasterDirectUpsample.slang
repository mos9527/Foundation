// DIRECT uses the same edge-aware footprint and material response for both
// downstream screen-space hits and the fused direct-only output.
void UpsampleDirect(Texture2D<float4> filteredD, Texture2D<float4> filteredS,
                    uint2 pixel, uint2 extent, uint2 grid, float4 material, float4 packed,
                    float3 n, float3 v, out float4 d, out float4 s)
{
    d = s = 0;
    if (all(extent == grid))
    {
        d = filteredD[pixel];
        s = filteredS[pixel];
    }
    else
    {
        uint2 lo, hi, p0, p1;
        float2 f;
        RasterFilterFootprint(pixel, extent, grid, lo, hi, p0, p1, f);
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
    d = min(d, 65504);
    s = min(s, 65504);
}
