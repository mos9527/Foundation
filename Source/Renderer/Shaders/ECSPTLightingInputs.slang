import IPTLightingGrid;
import IFlags;

[[SpecializationConstant]] uint sampling;
[[vk::push_constant]] uint frameIndex;
Texture2D<float4> inputDiffuse;
Texture2D<float4> inputSpecular;
RWTexture2D<float4> noisyDiffuse;
RWTexture2D<float4> noisySpecular;
#ifdef PT_REDUCE_GUIDES
Texture2D<float4> normalRoughness;
Texture2D<float> linearDepth;
Texture2D<float2> motion;
[[vk::image_format("rgb10_a2")]] RWTexture2D<float4> reducedNormalRoughness;
RWTexture2D<float> reducedDepth;
RWTexture2D<float2> reducedMotion;
#endif

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 size;
    noisyDiffuse.GetDimensions(size.x, size.y);
    if (any(pixel >= size))
        return;
    PTLightingSampling mode = PTLightingSampling(sampling);
    uint2 step = PTLightingStep(mode);
#ifdef PT_REDUCE_GUIDES
    uint2 source = pixel * step;
    reducedNormalRoughness[pixel] = normalRoughness[source];
    reducedDepth[pixel] = linearDepth[source];
    reducedMotion[pixel] = motion[source]; // Previous minus current UV, independent of resolution.
#endif
    uint2 d = pixel, s = pixel;
    if (PTUsesCheckerboard(mode) && size.x > 1u)
    {
        // Noisy signals occupy the left half of a logically full-width NRD texture.
        if (pixel.x >= (size.x + 1u) / 2u)
            return;
        uint diffuseColumn = PTDiffuseColumn(pixel.y, frameIndex);
        d.x = pixel.x * 2u + diffuseColumn;
        s.x = pixel.x * 2u + (diffuseColumn ^ 1u);
    }
    noisyDiffuse[pixel] = d.x < size.x ? inputDiffuse[d * step] : float4(0);
    noisySpecular[pixel] = s.x < size.x ? inputSpecular[s * step] : float4(0);
}
