import IGTAOUpsample;

Texture2D<float> halfAO;
Texture2D<float> depth;
RWTexture2D<float> aoOutput;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 extent;
    depth.GetDimensions(extent.x, extent.y);
    if (all(pixel < extent))
        aoOutput[pixel] = UpsampleGTAO(halfAO, depth, pixel, extent, depth[pixel]);
}
