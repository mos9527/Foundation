// Sample the nearest surface to each trace texel center. Break ties toward the lower pixel.
public uint2 RasterSamplePixel(uint2 tap, uint2 extent, uint2 size)
{
    return ((2u * tap + 1u) * extent - 1u) / (2u * size);
}

// Invert the center mapping, including the alternating spacing at fractional scales.
public void RasterFilterFootprint(uint2 pixel, uint2 extent, uint2 size,
                                  out uint2 lo, out uint2 hi, out uint2 p0, out uint2 p1, out float2 f)
{
    uint2 count = (2u * (pixel + 1u) * size + extent) / (2u * extent);
    lo = max(count, 1u) - 1u;
    hi = min(count, size - 1u);
    p0 = RasterSamplePixel(lo, extent, size);
    p1 = RasterSamplePixel(hi, extent, size);
    f = saturate((float2(pixel) - float2(p0)) / float2(max(p1 - p0, 1u)));
}
