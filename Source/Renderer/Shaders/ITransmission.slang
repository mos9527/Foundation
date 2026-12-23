import IMaterialTexture;
import ICommon;
import IBindless;

public float SampleMaterialTransmission(UBO globals, GSMaterial material, float2 uv, SamplerState texSampler)
{
    float tr = material.transmissionFactor;
    if (material.transmissionTexture != ~0u)
        tr *= MaterialSampleLevel(globals, material.transmissionTexture, material.transmissionUV, texSampler, uv, 0).r;
    float metallic = material.metallicFactor;
    if (material.metallicRoughnessTexture != ~0u)
        metallic *= MaterialSampleLevel(globals, material.metallicRoughnessTexture, material.metallicRoughnessUV,
                                        texSampler, uv, 0).b;
    return saturate(tr) * (1.0f - saturate(metallic));
}
