// March through the full-resolution pixel nearest each fog texel center.
// Break ties toward the lower pixel to retain the even-pixel grid at 50%.
uint2 FogSamplePixel(uint2 tap, uint2 extent, uint2 traceExtent)
{
    return ((2u * tap + 1u) * extent - 1u) / (2u * traceExtent);
}
