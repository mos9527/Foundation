Texture2D<uint> frontInstance;
StructuredBuffer<uint> frontMatches;
[[vk::image_format("rgba8")]] RWTexture2D<float4> debugOutput;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint width, height;
    frontInstance.GetDimensions(width, height);
    if (any(pixel >= uint2(width, height))) return;
    uint count = frontMatches[pixel.y * width + pixel.x];
    bool covered = frontInstance[pixel] != 0;
    float3 color = count > 1 ? float3(1,0,1) : count != uint(covered) ? float3(1,0,0) :
                   covered ? float3(0,1,0) : float3(0);
    debugOutput[pixel] = float4(color, 1);
}
