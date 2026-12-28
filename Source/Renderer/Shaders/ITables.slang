import IBindless;
import IMath;

public SamplerState gLutSampler;

// Coordinate mapping for the GGX IOR tables; see Scripts/GGXPrecompute.slang.
float ZFromIor(float ior) {
    return sqrt(abs((ior - 1.0f) / (ior + 1.0f)));
}

public float SampleGGXLutEIOR(uint32_t ggxLutEIORIndex, uint32_t ggxLutEIORInvIndex, float mu, float roughness, float ior) {
    uint32_t lut = ior > 1.0f ? ggxLutEIORIndex : ggxLutEIORInvIndex;
    float z = ZFromIor(ior > 1.0f ? ior : 1.0f / ior);
    return gTextures3D[NonUniformResourceIndex(lut)].SampleLevel(gLutSampler, float3(mu, roughness, z), 0).x;
}
public float2 SampleGGXLutE(uint32_t ggxLutEIndex, float mu, float roughness) {
    return gTextures2D[NonUniformResourceIndex(ggxLutEIndex)].SampleLevel(gLutSampler, float2(mu, roughness), 0).xy;
}
public float SampleGGXLutEavg(uint32_t ggxLutEavgIndex, float roughness) {
    return gTextures2D[NonUniformResourceIndex(ggxLutEavgIndex)].SampleLevel(gLutSampler, float2(roughness, 0.5f), 0).x;
}
public float SampleGGXLutEIORavg(uint32_t ggxLutEIORavgIndex, uint32_t ggxLutEIORInvavgIndex, float roughness, float ior) {
    uint32_t lut = ior > 1.0f ? ggxLutEIORavgIndex : ggxLutEIORInvavgIndex;
    float z = ZFromIor(ior > 1.0f ? ior : 1.0f / ior);
    return gTextures2D[NonUniformResourceIndex(lut)].SampleLevel(gLutSampler, float2(roughness, z), 0).x;
}
public float4 SampleSheenLTC(uint32_t sheenLtcIndex, float mu, float roughness) {
    if (sheenLtcIndex == ~0u) return float4(0.0f);
    return gTextures2D[NonUniformResourceIndex(sheenLtcIndex)].SampleLevel(gLutSampler, float2(mu, roughness), 0);
}

float LoadBlueNoiseTexel(uint textureIndex, uint2 pixel, uint frame, uint size, uint atlasHeight)
{
    uint2 xy = pixel & (size - 1u);
    xy.y = (xy.y + frame * size) & (atlasHeight - 1u);
    float unorm = gTextures2D[textureIndex].Load(int3(xy, 0)).r;
    // Center each R8 rank in its bin, so thresholds are strictly inside (0, 1).
    return (unorm * 255.0f + 0.5f) / 256.0f;
}

// A fixed frame gives spatial blue noise. Advance the frame for spatiotemporal sampling.
public float LoadBlueNoise(uint textureIndex, uint2 pixel, uint frame = 0u)
{
    uint size, atlasHeight;
    gTextures2D[textureIndex].GetDimensions(size, atlasHeight);
    return LoadBlueNoiseTexel(textureIndex, pixel, frame, size, atlasHeight);
}

// Translate a whole slice for each dimension and each trip through the atlas.
// Jitter within each R8 rank so intervals narrower than 1/256 remain reachable.
public float SampleBlueNoise(uint textureIndex, uint2 pixel, uint sampleIndex, uint dimension, float withinBin)
{
    uint size, atlasHeight;
    gTextures2D[textureIndex].GetDimensions(size, atlasHeight);
    uint cycle = sampleIndex >> (firstbithigh(atlasHeight) - firstbithigh(size));
    uint offset = hash(uint2(dimension, cycle));
    uint2 xy = pixel + uint2(offset, offset >> 16u);
    float rank = LoadBlueNoiseTexel(textureIndex, xy, sampleIndex + (offset >> 8u), size, atlasHeight);
    return min(rank + (withinBin - 0.5f) / 256.0f, asfloat(0x3f7fffffu));
}

// Enderton et al., Stochastic Transparency. The random decision represents coverage,
// which glTF treats separately from transmission. See also Wyman and McGuire, Hashed Alpha Testing.
// https://research.nvidia.com/publication/2011-08_stochastic-transparency
// https://github.com/KhronosGroup/glTF/tree/main/extensions/2.0/Khronos/KHR_materials_transmission#interaction-with-alpha-coverage
// https://research.nvidia.com/labs/rtr/publication/wyman2017hashed/
public bool BlueNoiseCovered(float opacity, uint textureIndex, uint2 pixel, uint sampleIndex, uint layer)
{
    if (opacity >= 1.0f) return true;
    if (opacity <= 0.0f) return false;
    float withinBin = uintToFloat(hash(uint4(pixel, layer, sampleIndex)));
    return SampleBlueNoise(textureIndex, pixel, sampleIndex, layer, withinBin) < opacity;
}
