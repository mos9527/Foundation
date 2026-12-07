// Sample the nearest surface to each trace texel center. Break ties toward the lower pixel.
public uint2 RasterSamplePixel(uint2 tap, uint2 extent, uint2 size)
{
    return ((2u * tap + 1u) * extent - 1u) / (2u * size);
}
