import ICommon;
import IFlags;
import glsl;

[[SpecializationConstant]] uint flags;
RWTexture2D<uint> overdraw;

#ifdef RASTER_MASKED
import IGPUScene;
import IMaterialTexture;
import IRasterMaterial;
import IRasterMeshlet;
import IScreenSpace;

uniform UBO globalParams;
ByteAddressBuffer materials;
SamplerState textureSampler;

float4 SampleCoverage(uint texture, GSUVTransform mapping, float2 uv, uint channel)
{
    if (flags & uint(ViewFlagsBits.ForceTextureLOD0))
        return MaterialSampleLevel(globalParams, texture, mapping, textureSampler, uv, 0, channel);
    return MaterialSample(globalParams, texture, mapping, textureSampler, uv, channel);
}

float Coverage(MaskedVertex v, uint2 pixel)
{
    if (flags & uint(ViewFlagsBits.Meshlet)) return 1;
    GSMaterial m = GSLoad<GSMaterial>(materials, globalParams.materials.offset + v.materialIndex);
    uint channel = MaterialFeedbackChannel(globalParams, pixel, true);
    float a = m.baseColorFactor.a;
    if (m.baseColorTexture != ~0u)
        a *= SampleCoverage(m.baseColorTexture, m.baseColorUV, v.uv, channel).a;
    if (RasterAlpha(m, a) <= 0) discard;
    // Debug views can route the two post-opaque queues through visibility.
    if (m.alphaMode != GSAlphaMode::Stochastic) return 1;
    if (m.transmissionFactor > 0 && !(globalParams.dbgMaterialFlags & uint(MaterialFlagsBits.DbgDiffuseOnly)))
    {
        float metal = m.metallicFactor;
        if (m.metallicRoughnessTexture != ~0u)
            metal *= SampleCoverage(m.metallicRoughnessTexture, m.metallicRoughnessUV, v.uv, channel).b;
        float transmission = m.transmissionFactor * (1 - saturate(metal));
        if (transmission > 0 && m.transmissionTexture != ~0u)
            transmission *= SampleCoverage(m.transmissionTexture, m.transmissionUV, v.uv, channel).r;
        if (transmission > 0) return 1;
    }
    a = saturate(a);
    if (!RasterSurfaceCovered(globalParams, a, pixel, v.instanceID - globalParams.instances.offset, v.coverageOffset))
        discard;
    return a;
}
#endif

[shader("fragment")]
uint main(
#ifdef RASTER_MASKED
    MaskedVertex v,
#else
    float4 position : SV_Position,
#endif
    [[vk::location(4)]] nointerpolation uint triangle : TEXCOORD4,
    bool front : SV_IsFrontFace) : SV_Target0
{
#ifdef RASTER_MASKED
    uint2 pixel = uint2(v.pos.xy);
    float a = Coverage(v, pixel);
    // Store the exact two-bit reactive mask of the winning sample, before compute resampling.
    uint reactive = uint(round(6 * a * (1 - a)));
#else
    uint2 pixel = uint2(position.xy);
    uint reactive = 0;
#endif
    if (flags & uint(ViewFlagsBits.Overdraw))
        imageAtomicAdd(overdraw, int2(pixel), 1);
    return (triangle + 1) | (front ? 0 : kVisibilityBackFace) | (reactive << kVisibilityReactiveShift);
}
