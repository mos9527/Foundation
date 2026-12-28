import ICommon;
import IMath;
import IGTAOUpsample;

uniform UBO globalParams;
Texture2D<float> halfAO;
Texture2D<float> depth;
Texture2D<float4> RT1;
RWTexture2D<float> aoOutput;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 extent;
    depth.GetDimensions(extent.x, extent.y);
    if (any(pixel >= extent)) return;
    float3 normal = unpackUnitOctahedralSnorm(RT1[pixel].xy * 2 - 1);
    aoOutput[pixel] = UpsampleGTAO(halfAO, depth, RT1, pixel, extent, depth[pixel], normal, globalParams.proj);
}
