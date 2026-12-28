import IMath;

public float GTAOViewDepth(float z, float4x4 proj)
{
    return (proj[2][3] - z * proj[3][3]) / (proj[2][2] - z * proj[3][2]);
}

public float UpsampleGTAO(Texture2D<float> halfAO, Texture2D<float> depth, Texture2D<float4> normals,
                          uint2 pixel, uint2 fullExtent, float centerDepth, float3 normal, float4x4 proj)
{
    if (centerDepth <= EPS)
        return 1;

    float z = GTAOViewDepth(centerDepth, proj);
    uint2 halfExtent = (fullExtent + 1u) / 2u;
    uint2 basePixel = pixel / 2u;
    float sumAO = 0, sumWeight = 0;
    [unroll] for (int y = -1; y <= 1; ++y)
    {
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            // Half-res samples sit at even pixels, including the last pixel of an odd extent.
            int2 tap = int2(basePixel) + int2(x, y);
            float2 kernel = max(3 - abs(float2(pixel) - 2 * float2(tap)), 0);
            if (any(uint2(tap) >= halfExtent) || any(kernel == 0)) continue;
            float d = depth[2 * tap];
            if (d <= EPS) continue;
            float dz = abs(GTAOViewDepth(d, proj) - z) / max(z, 1e-4f);
            float3 n = unpackUnitOctahedralSnorm(normals[2 * tap].xy * 2 - 1);
            float edge = saturate(1 - 20 * dz) * saturate(8 * dot(n, normal) - 7);
            float weight = kernel.x * kernel.y * edge * edge;
            sumAO += halfAO[tap] * weight;
            sumWeight += weight;
        }
    }
    // An unresolved sliver has no evidence of occlusion from this surface.
    return sumWeight > 1e-4f ? saturate(sumAO / sumWeight) : 1;
}
