public float UpsampleGTAO(Texture2D<float> halfAO, SamplerState linearClamp, uint2 pixel, uint2 fullExtent)
{
    // Half-res texel i samples full-res pixel 2*i, even at odd frame sizes.
    uint2 halfExtent = (fullExtent + 1u) / 2u;
    float2 uv = (float2(pixel) * 0.5f + 0.5f) / float2(halfExtent);
    return halfAO.SampleLevel(linearClamp, uv, 0);
}
