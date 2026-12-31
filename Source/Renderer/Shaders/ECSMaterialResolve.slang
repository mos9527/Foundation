import IGPUScene;
import IMaterialTexture;
import ICommon;
import IFlags;
import IMath;
import IRasterMeshlet;
import IRasterMaterial;
import glsl;
#include "MaterialBins.h"

#ifdef MATERIAL_UNLIT
static const uint program = kRasterUnlit;
#else
static const uint program = kRasterStandard;
#endif
StructuredBuffer<uint> counts;
StructuredBuffer<MaterialTile> tiles;
#ifdef MATERIAL_CHECK
[[vk::image_format("r32ui")]] RWTexture2D<uint> writes;
#endif

[[SpecializationConstant]] uint flags;
uniform UBO globalParams;
ByteAddressBuffer instances, materials, primitive, dynamicPrimitives;
StructuredBuffer<MeshletTaskWork> inTasks;
Texture2D<uint> visibility;
SamplerState textureSampler;
[[vk::image_format("rgba8")]] RWTexture2D<float4> baseColorRoughness;
[[vk::image_format("rgb10_a2")]] RWTexture2D<float4> normalMetallic;
RWTexture2D<float4> emission;
RWTexture2D<uint> instanceID;

struct SurfaceInput
{
    float2 uv, dx, dy;
    uint channel;
};

struct SurfaceData
{
    float3 baseColor, normalTS;
    float roughness, metallic;
    float3 emission;
};

float4 SampleMaterialTexture(SurfaceInput input, uint textureIndex, GSUVTransform mapping)
{
    if (flags & uint(ViewFlagsBits.ForceTextureLOD0))
        return MaterialSampleLevel(globalParams, textureIndex, mapping, textureSampler, input.uv, 0, input.channel);
    return MaterialSampleGrad(globalParams, textureIndex, mapping, textureSampler, input.uv, input.dx, input.dy, input.channel);
}

SurfaceData StandardSurface(SurfaceInput input, GSMaterial m)
{
    SurfaceData s;
    s.baseColor = m.baseColorFactor.rgb;
    if (m.baseColorTexture != ~0u)
        s.baseColor *= SampleMaterialTexture(input, m.baseColorTexture, m.baseColorUV).rgb;
    float2 rm = float2(m.roughnessFactor, m.metallicFactor);
    if (program == kRasterStandard && m.metallicRoughnessTexture != ~0u)
        rm *= SampleMaterialTexture(input, m.metallicRoughnessTexture, m.metallicRoughnessUV).gb;
    s.roughness = rm.x;
    s.metallic = rm.y;
    s.normalTS = float3(0, 0, 1);
    if (m.normalTexture != ~0u)
    {
        float2 xy = (SampleMaterialTexture(input, m.normalTexture, m.normalUV).xy * 2 - 1) * m.normalScale;
        s.normalTS = float3(xy, sqrt(saturate(1 - dot(xy, xy))));
    }
    s.emission = m.emissiveFactor;
    if (m.emissiveTexture != ~0u)
        s.emission *= SampleMaterialTexture(input, m.emissiveTexture, m.emissiveUV).rgb;
    return s;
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

float3 Interpolate(uint2 pixel, float2 extent, RasterVertexData a, RasterVertexData b, RasterVertexData c,
                   out SurfaceInput input)
{
    float3 dx, dy;
    float3 bary = RasterBarycentrics(pixel, extent, a.pos, b.pos, c.pos, dx, dy);
    float2 ab = b.uv - a.uv, ac = c.uv - a.uv;
    input.uv = a.uv + ab * bary.y + ac * bary.z;
    input.dx = ab * dx.y + ac * dx.z;
    input.dy = ab * dy.y + ac * dy.z;
    input.channel = MaterialFeedbackChannel(globalParams, pixel, true);
    return bary;
}

[shader("compute")]
[numthreads(kMaterialTileSize, kMaterialTileSize, 1)]
void main(uint2 group : SV_GroupID, uint2 local : SV_GroupThreadID, uint lane : SV_GroupIndex)
{
    uint slot = group.y * kMaterialDispatchWidth + group.x;
    if (slot >= counts[program]) return;
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    uint2 grid = (extent + kMaterialTileSize - 1) / kMaterialTileSize;
    MaterialTile tile = tiles[program * grid.x * grid.y + slot];
    uint mask = lane < 32 ? tile.lanesLo : tile.lanesHi;
    if (!(mask & (1u << (lane % 32)))) return;
    uint2 pixel = uint2(tile.xy & 65535, tile.xy >> 16) * kMaterialTileSize + local;
    if (any(pixel >= extent)) return;
    uint id = visibility.Load(int3(pixel, 0));
    if (!id) return;

    uint key = (id & (kVisibilityBackFace - 1)) - 1;
    uint2 indices = RasterTaskIndices(inTasks, key / kMeshletMaxTriangles);
#ifdef VBD_STAGE
    if (globalParams.frameNumber == 0 && all(pixel == extent / 2))
        printf("[VBD] resolve word=0x%x instance=%u meshlet=%u triangle=%u\n",
               id, indices.y, indices.x, key % kMeshletMaxTriangles);
#endif
    RasterMeshlet mesh = LoadRasterMeshlet(globalParams, instances, primitive, dynamicPrimitives, indices);
#ifdef MATERIAL_CHECK
    // Low 16 bits count resolves. With one writer the upper half identifies its program.
    InterlockedAdd(writes[pixel], 1u | (program << 16));
#endif
    instanceID[pixel] = mesh.instanceID - globalParams.instances.offset;
    bool curve = GSInstanceType(mesh.instance) == kGSInstanceTypeCurve;
    if (flags & uint(ViewFlagsBits.Meshlet))
    {
        baseColorRoughness[pixel] = float4(unpackUnorm4x8(hash(curve ? 0u : mesh.meshletID)).xyz, 1);
        normalMetallic[pixel] = 0;
        emission[pixel] = 0;
        return;
    }

    if (mesh.instance.materialIndex >= globalParams.materials.count)
    {
        // Missing binding. Keep the winning depth and instance, and bypass all material fetches.
        baseColorRoughness[pixel] = float4(1, 0, 1, 1);
        normalMetallic[pixel] = float4(.5f, .5f, PackRasterMetallic(0, true), 0);
        emission[pixel] = float4(1, 0, 1, 0);
        return;
    }
    uint3 corners = RasterCorners(mesh, key % kMeshletMaxTriangles);
    RasterVertexData a = RasterVertex(globalParams, mesh, corners.x);
    RasterVertexData b = RasterVertex(globalParams, mesh, corners.y);
    RasterVertexData c = RasterVertex(globalParams, mesh, corners.z);
    SurfaceInput input;
    float3 t = Interpolate(pixel, extent, a, b, c, input);
    GSMaterial m = GSLoad<GSMaterial>(materials, globalParams.materials.offset + mesh.instance.materialIndex);
    SurfaceData s = StandardSurface(input, m);
    if (flags & uint(ViewFlagsBits.TextureLOD))
    {
        float3 color = 0;
        if (m.baseColorTexture != ~0u)
            color = MaterialMipColor(globalParams, m.baseColorTexture, m.baseColorUV, input.dx, input.dy,
                                     (flags & uint(ViewFlagsBits.ForceTextureLOD0)) != 0);
        baseColorRoughness[pixel] = float4(color, 1);
        normalMetallic[pixel] = 0;
        emission[pixel] = 0;
        return;
    }
    if (globalParams.dbgMaterialFlags & uint(MaterialFlagsBits.DbgWhiteBaseColor))
        s.baseColor = 1;
    if (globalParams.dbgMaterialFlags & uint(MaterialFlagsBits.DbgDiffuseOnly))
    {
        s.roughness = 1;
        s.metallic = 0;
    }
    float3 N = a.normal * t.x + b.normal * t.y + c.normal * t.z;
    float3 T = a.tangent * t.x + b.tangent * t.y + c.tangent * t.z;
    float3 B = a.bitangent * t.x + b.bitangent * t.y + c.bitangent * t.z;
    float3 normal = T * s.normalTS.x + B * s.normalTS.y + N * s.normalTS.z;
    normal = dot(normal, normal) > 1e-20f ? normalize(normal) : a.normal;
    if ((id & kVisibilityBackFace) && !curve && m.cullMode == GSCullMode::None)
        normal = -normal;
    // The RT direct path can alias RT2 as base diffuse, so store the complete unlit color here.
    if (program == kRasterUnlit)
        s.emission += s.baseColor;
    else if ((flags & uint(ViewFlagsBits.RasterLightmap)) && mesh.lightmapST.x > 0)
    {
        float2 uv = a.lightmapUV * t.x + b.lightmapUV * t.y + c.lightmapUV * t.z;
        float3 baked = SampleLightmap(uv, normal);
        if (flags & (uint(ViewFlagsBits.LightmapUnlit) | uint(ViewFlagsBits.LightmapLightingOnly)))
            s.emission = baked;
        else
            s.emission += baked * s.baseColor * (1 - saturate(s.metallic));
    }
    baseColorRoughness[pixel] = float4(s.baseColor, s.roughness);
    normalMetallic[pixel] = float4(packUnitOctahedralSnorm(normal) * 0.5f + 0.5f, PackRasterMetallic(s.metallic, program == kRasterUnlit),
                                    float(id >> kVisibilityReactiveShift) / 3.0f);
    emission[pixel] = float4(s.emission, 0);
}
