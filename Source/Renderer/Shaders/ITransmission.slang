import ICommon;
import IBindless;

public float SampleMaterialTransmission(GSMaterial material, float2 uv, SamplerState texSampler)
{
    float tr = material.transmissionFactor;
    if (material.transmissionTexture != ~0u)
        tr *= gTextures2D[NonUniformResourceIndex(material.transmissionTexture)].SampleLevel(texSampler, uv, 0).r;
    float metallic = material.metallicFactor;
    if (material.metallicRoughnessTexture != ~0u)
        metallic *= gTextures2D[NonUniformResourceIndex(material.metallicRoughnessTexture)].SampleLevel(texSampler, uv, 0).b;
    return saturate(tr) * (1.0f - saturate(metallic));
}
