import IGPUScene;
import IMaterialTexture;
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
    uint32_t hashed = hash(input.meshlet == ~0u ? 0u : input.meshlet);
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
        color = MaterialMipColor(globalParams, material.baseColorTexture, material.baseColorUV, ddx(input.uv), ddy(input.uv),
                                 (flags & uint32_t(ViewFlagsBits.ForceTextureLOD0)) != 0);
    }
    output.RT0 = float4(color, 1.0f);
    output.RT1 = float4(0);
    output.RT2 = float3(0);
    output.RT3 = input.instanceID - globalParams.instances.offset;
    return output;
}

float4 SampleMaterialTexture(uint textureIndex, GSUVTransform mapping, float2 uv, uint channel)
{
    if ((flags & uint32_t(ViewFlagsBits.ForceTextureLOD0)) != 0)
        return MaterialSampleLevel(globalParams, textureIndex, mapping, textureSampler, uv, 0, channel);
    return MaterialSample(globalParams, textureIndex, mapping, textureSampler, uv, channel);
}

// FLM RGB9E5 DC + signed half L1 bands, followed by the resolved linear unlit color.
struct LightmapTexel
{
    uint dc;
    uint2 y, z, x;
    uint unlit;
};

float3 DecodeLightmapRGB9E5(uint c)
{
    return float3(c & 511u, (c >> 9) & 511u, (c >> 18) & 511u) * exp2(float(c >> 27) - 24);
}

float3 DecodeLightmapBand(uint2 b)
{
    return f16tof32(uint3(b.x & 65535u, b.x >> 16, b.y & 65535u));
}

float3 ReadLightmap(int2 p, float3 n)
{
    p = clamp(p, 0, int(globalParams.lightmapSize) - 1);
    uint64_t address = (uint64_t(globalParams.lightmapTexelsHi) << 32) | globalParams.lightmapTexelsLo;
    uint index = p.y * globalParams.lightmapSize + p.x;
    LightmapTexel t = Ptr<LightmapTexel, Access.Read, AddressSpace.Device>(address)[index];
    if (flags & uint(ViewFlagsBits.LightmapUnlit))
        return DecodeLightmapRGB9E5(t.unlit);
    float3 l1 = DecodeLightmapBand(t.x) * n.x + DecodeLightmapBand(t.y) * n.y + DecodeLightmapBand(t.z) * n.z;
    return 0.28209479f * DecodeLightmapRGB9E5(t.dc) + 0.48860251f * l1;
}

float3 SampleLightmap(float2 uv, float3 n)
{
    float2 f = uv * globalParams.lightmapSize - 0.5f;
    int2 p = int2(floor(f));
    f = frac(f);
    float3 a = lerp(ReadLightmap(p, n), ReadLightmap(p + int2(1, 0), n), f.x);
    float3 b = lerp(ReadLightmap(p + int2(0, 1), n), ReadLightmap(p + 1, n), f.x);
    return max(0, lerp(a, b, f.y));
}

Fragment drawGBuffer(V2F input, float2 fragCoord, bool frontFace){
    Fragment output;
    uint channel = MaterialFeedbackChannel(globalParams, uint2(fragCoord), true);
    int materialFlags = globalParams.dbgMaterialFlags;
    GSMaterial material = GSLoad<GSMaterial>(materials, globalParams.materials.offset + input.materialIndex);
    float4 baseColor = material.baseColorFactor;
    if (material.baseColorTexture != ~0u)
        baseColor *= SampleMaterialTexture(material.baseColorTexture, material.baseColorUV, input.uv, channel);
    if ((materialFlags & uint32_t(MaterialFlagsBits.DbgWhiteBaseColor)) != 0u)
        baseColor = float4(1.0f, 1.0f, 1.0f, baseColor.a);
    bool diffuseOnly = (materialFlags & uint32_t(MaterialFlagsBits.DbgDiffuseOnly)) != 0u;
    float4 pbrMetalRough = float4(1, material.roughnessFactor, material.metallicFactor, 1);
    if (material.metallicRoughnessTexture != ~0u)
        pbrMetalRough *= SampleMaterialTexture(material.metallicRoughnessTexture, material.metallicRoughnessUV,
                                              input.uv, channel);
    float transmission = diffuseOnly ? 0.0f : material.transmissionFactor * (1.0f - saturate(pbrMetalRough.z));
    if (transmission > 0.0f && material.transmissionTexture != ~0u)
        transmission *= SampleMaterialTexture(material.transmissionTexture, material.transmissionUV, input.uv, channel).r;
    // Diagnostic views draw post-opaque geometry in the G-buffer without dithering its silhouette.
    float coverage = 1;
    if (baseColor.a <= 0) discard;
    if (material.alphaMode == GSAlphaMode::Stochastic && transmission <= 0)
    {
        coverage = saturate(baseColor.a);
        uint instance = input.instanceID - globalParams.instances.offset;
        if (!RasterSurfaceCovered(globalParams, coverage, uint2(fragCoord), instance, input.coverageOffset))
            discard;
    }
    float4 normalTBN = float4(0,0,1,0);
    if (material.normalTexture != ~0u)
    {
        float2 xy = (SampleMaterialTexture(material.normalTexture, material.normalUV, input.uv, channel).xy * 2 - 1)
                  * material.normalScale;
        normalTBN.xyz = float3(xy, sqrt(saturate(1.0 - dot(xy, xy))));
    }
    if (diffuseOnly)
    {
        pbrMetalRough.y = 1.0f;
        pbrMetalRough.z = 0.0f;
    }
    float4 emissive = float4(material.emissiveFactor,0);
    if (material.emissiveTexture != ~0u)
        emissive *= SampleMaterialTexture(material.emissiveTexture, material.emissiveUV, input.uv, channel);
    // -- GBuffer Packing
    float3 normal = normalize(input.tangent * normalTBN.x + input.bitangent * normalTBN.y + input.normal * normalTBN.z);
    // Orient explicit two-sided materials after normal mapping, including baked lighting.
    if (!frontFace && input.meshlet != ~0u && material.cullMode == GSCullMode::None)
        normal = -normal;
    float2 normalOct = packUnitOctahedralSnorm(normal) * 0.5f + 0.5f;
    output.RT0 = float4(baseColor.xyz, pbrMetalRough.y); // BaseColor, Roughness
    // Use the spare two alpha bits for a moderate reactive mask at fractional coverage.
    output.RT1 = float4(normalOct, pbrMetalRough.z, 2.0f * coverage * (1.0f - coverage));
    output.RT2 = emissive.xyz;
    if ((flags & uint(ViewFlagsBits.RasterLightmap)) && input.lightmapUV.x >= 0)
    {
        // Evaluate directional irradiance after normal mapping. RT2 already feeds the
        // full-resolution diffuse base, so lighting needs no extra attachment or resolve.
        float3 baked = SampleLightmap(input.lightmapUV, normal);
        if (flags & (uint(ViewFlagsBits.LightmapUnlit) | uint(ViewFlagsBits.LightmapLightingOnly)))
            output.RT2 = baked;
        else
            output.RT2 += baked * baseColor.rgb * (1 - saturate(pbrMetalRough.z));
    }
    output.RT3 = input.instanceID - globalParams.instances.offset;
    return output;
}

import glsl; // https://github.com/shader-slang/slang/issues/4120
[shader("fragment")]
Fragment main(V2F input, float2 fragCoord : SV_Position, bool frontFace : SV_IsFrontFace)
{
    Fragment output;
    if ((flags & uint32_t(ViewFlagsBits.Meshlet)) != 0)
        output = drawMeshlet(input);
    else
    {
        output = drawGBuffer(input, fragCoord, frontFace);
        if ((flags & uint32_t(ViewFlagsBits.TextureLOD)) != 0)
            output = drawTextureLOD(input);
    }
    if ((flags & uint32_t(ViewFlagsBits.Overdraw)) != 0)
        imageAtomicAdd(overdraw, int2(fragCoord), 1);
    return output;
}
