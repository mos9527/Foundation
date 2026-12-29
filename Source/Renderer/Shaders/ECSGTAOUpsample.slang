import IMath;
import IGTAOUpsample;

SamplerState linearClamp;
Texture2D<float> halfAO;
Texture2D<float> depth;
RWTexture2D<float> aoOutput;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 extent;
    depth.GetDimensions(extent.x, extent.y);
    if (any(pixel >= extent)) return;
    aoOutput[pixel] = depth[pixel] <= EPS ? 1.0f : UpsampleGTAO(halfAO, linearClamp, pixel, extent);
}
