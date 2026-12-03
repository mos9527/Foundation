import IGPUScene;
import IBindless;
import ICommon;
import IFlags;
import IScreenSpace;
import IMath;
[[SpecializationConstant]] int flags;
uniform UBO globalParams;
ByteAddressBuffer materials;
SamplerState textureSampler;
RWTexture2D<uint32_t> overdraw;
struct Fragment
{
    float4 RT0 : SV_Target0;
    float4 RT1 : SV_Target1;
    float3 RT2 : SV_Target2;
    uint32_t RT3 : SV_Target3; // Instance ID map for picking
};

Fragment drawMeshlet(V2F input)
{
    Fragment output;
    uint32_t hashed = hash(input.meshlet);
    output.RT0 = float4(unpackUnorm4x8(hashed).xyz, 1.0);
    output.RT1 = float4(0);
    output.RT2 = float3(0);
    output.RT3 = input.instanceID - globalParams.instances.offset;
    return output;
}

Fragment drawTextureLOD(V2F input)
{
    Fragment output;
    GSMaterial material = GSLoad<GSMaterial>(materials, globalParams.materials.offset + input.materialIndex);
    float3 color = float3(0.0f);
    if (material.baseColorTexture != ~0u)
    {
        uint width, height;
        gTextures2D[NonUniformResourceIndex(material.baseColorTexture)].GetDimensions(width, height);
        float mipLevel = (flags & uint32_t(ViewFlagsBits.ForceTextureLOD0)) != 0
            ? 0.0f
            : ApproximateMipLevelFromUVGradient(ddx(input.uv), ddy(input.uv), width, height);
        color = VisualizeApproximateMipLevel(mipLevel);
    }
    output.RT0 = float4(color, 1.0f);
    output.RT1 = float4(0);
    output.RT2 = float3(0);
    output.RT3 = input.instanceID - globalParams.instances.offset;
    return output;
}

float4 SampleMaterialTexture(uint textureIndex, float2 uv)
{
    if ((flags & uint32_t(ViewFlagsBits.ForceTextureLOD0)) != 0)
        return gTextures2D[NonUniformResourceIndex(textureIndex)].SampleLevel(textureSampler, uv, 0);
    return gTextures2D[NonUniformResourceIndex(textureIndex)].Sample(textureSampler, uv);
}

Fragment drawGBuffer(V2F input, float2 fragCoord){
    Fragment output;
    int materialFlags = globalParams.dbgMaterialFlags;
    GSMaterial material = GSLoad<GSMaterial>(materials, globalParams.materials.offset + input.materialIndex);
    float4 baseColor = material.baseColorFactor;
    if (material.baseColorTexture != ~0u)
        baseColor *= SampleMaterialTexture(material.baseColorTexture, input.uv);
    if ((materialFlags & uint32_t(MaterialFlagsBits.DbgWhiteBaseColor)) != 0u)
        baseColor = float4(1.0f, 1.0f, 1.0f, baseColor.a);
    bool diffuseOnly = (materialFlags & uint32_t(MaterialFlagsBits.DbgDiffuseOnly)) != 0u;
    float4 pbrMetalRough = float4(1, material.roughnessFactor, material.metallicFactor, 1);
    if (material.metallicRoughnessTexture != ~0u)
        pbrMetalRough *= SampleMaterialTexture(material.metallicRoughnessTexture, input.uv);
    float transmission = diffuseOnly ? 0.0f : material.transmissionFactor * (1.0f - saturate(pbrMetalRough.z));
    if (transmission > 0.0f && material.transmissionTexture != ~0u)
        transmission *= SampleMaterialTexture(material.transmissionTexture, input.uv).r;
    uint instance = input.instanceID - globalParams.instances.offset;
    float coverage = RasterCoverageOpacity(baseColor.a, transmission);
    if (!RasterSurfaceCovered(globalParams, coverage,
                              uint2(fragCoord), instance, input.coverageOffset))
        discard;
    float4 normalTBN = float4(0,0,1,0);
    if (material.normalTexture != ~0u)
    {
        float2 xy = (SampleMaterialTexture(material.normalTexture, input.uv).xy * 2 - 1) * material.normalScale;
        normalTBN.xyz = float3(xy, sqrt(saturate(1.0 - dot(xy, xy))));
    }
    if (diffuseOnly)
    {
        pbrMetalRough.y = 1.0f;
        pbrMetalRough.z = 0.0f;
    }
    float4 emissive = float4(material.emissiveFactor,0);
    if (material.emissiveTexture != ~0u)
        emissive *= SampleMaterialTexture(material.emissiveTexture, input.uv);
    // -- GBuffer Packing
    float3 normal = normalize(input.tangent * normalTBN.x + input.bitangent * normalTBN.y + input.normal * normalTBN.z);
    float2 normalOct = packUnitOctahedralSnorm(normal) * 0.5f + 0.5f;
    output.RT0 = float4(baseColor.xyz, pbrMetalRough.y); // BaseColor, Roughness
    // Use the spare two alpha bits for a moderate reactive mask at fractional coverage.
    output.RT1 = float4(normalOct, pbrMetalRough.z, 2.0f * coverage * (1.0f - coverage));
    output.RT2 = float3(emissive.xyz); // Emissive
    output.RT3 = input.instanceID - globalParams.instances.offset;
    return output;
}

import glsl; // https://github.com/shader-slang/slang/issues/4120
[shader("fragment")]
Fragment main(V2F input, float2 fragCoord : SV_Position /* pixel space */)
{
    Fragment output;
    if ((flags & uint32_t(ViewFlagsBits.Meshlet)) != 0)
        output = drawMeshlet(input);
    else if ((flags & uint32_t(ViewFlagsBits.TextureLOD)) != 0)
        output = drawTextureLOD(input);
    else
        output = drawGBuffer(input, fragCoord);
    if ((flags & uint32_t(ViewFlagsBits.Overdraw)) != 0)
        imageAtomicAdd(overdraw, int2(fragCoord), 1);
    return output;
}
