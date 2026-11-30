Texture2D<float4> inputDiffuse;
Texture2D<float4> inputSpecular;
Texture2D<float4> filteredDiffuse;
Texture2D<float4> filteredSpecular;
Texture2D<float4> diffuseFactor;
Texture2D<float4> specularFactor;
RWTexture2D<float4> outputDiffuse;
RWTexture2D<float4> outputSpecular;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 size;
    outputDiffuse.GetDimensions(size.x, size.y);
    if (any(pixel >= size))
        return;

    float4 factor = diffuseFactor[pixel];
    if (factor.a > 0.0f)
    {
        outputDiffuse[pixel] = float4(filteredDiffuse[pixel].rgb * factor.rgb, 1.0f);
        outputSpecular[pixel] = float4(filteredSpecular[pixel].rgb * specularFactor[pixel].rgb, 1.0f);
    }
    else
    {
        outputDiffuse[pixel] = inputDiffuse[pixel];
        outputSpecular[pixel] = inputSpecular[pixel];
    }
}
