import IMath;

public float UpsampleGTAO(Texture2D<float> halfAO, Texture2D<float> depth, uint2 pixel,
                          uint2 fullExtent, float centerDepth)
{
    if (centerDepth <= EPS)
        return 1;

    uint2 halfExtent = (fullExtent + 1u) / 2u;
    uint2 basePixel = pixel / 2u;
    float sumAO = 0, sumWeight = 0;
    for (int y = -1; y <= 1; ++y)
    {
        for (int x = -1; x <= 1; ++x)
        {
            int2 halfPixel = clamp(int2(basePixel) + int2(x, y), int2(0), int2(halfExtent) - 1);
            uint2 fullSample = min(uint2(halfPixel) * 2u, fullExtent - 1u);
            float sampleDepth = depth.Load(int3(fullSample, 0));
            float weight = sampleDepth <= EPS ? 0 : 1.0f / (1.0f + abs(centerDepth - sampleDepth) * 96.0f);
            sumAO += halfAO.Load(int3(halfPixel, 0)) * weight;
            sumWeight += weight;
        }
    }
    return sumWeight > 0 ? saturate(sumAO / sumWeight) : 1;
}
