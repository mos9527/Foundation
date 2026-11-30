Texture2D<float4> sourceDiffuse;
Texture2D<float4> sourceSpecular;
RWTexture2D<float4> outputRadiance;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint width, height;
    outputRadiance.GetDimensions(width, height);
    if (any(pixel >= uint2(width, height)))
        return;
    uint fullWidth, fullHeight;
    sourceDiffuse.GetDimensions(fullWidth, fullHeight);
    uint2 lastPixel = uint2(fullWidth, fullHeight) - 1u;
    float3 radiance = float3(0.0f);
    for (uint y = 0u; y < 2u; ++y)
        for (uint x = 0u; x < 2u; ++x)
        {
            uint2 sourcePixel = min(pixel * 2u + uint2(x, y), lastPixel);
            radiance += (sourceDiffuse.Load(int3(sourcePixel, 0)).rgb +
                         sourceSpecular.Load(int3(sourcePixel, 0)).rgb) * 0.25f;
        }
    outputRadiance[pixel] = float4(clamp(radiance, 0.0f, 65504.0f), 1.0f);
}
