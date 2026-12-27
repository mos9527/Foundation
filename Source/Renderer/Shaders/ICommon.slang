import IMath;
import IFlags;
public static const uint kMeshIndirectPerDrawMeshlets = 32768; // Keep groupCountY below 65536.
public static const uint kImplicitMeshletIndices = 32 * 3;
public static const uint kMaterialShaderBlockPrincipled = 0;
public static const uint kMaterialShaderBlockHair = 1;
#include "../../Resource/GeometryData.h"
#include "../../Resource/MaterialData.h"
#include "GPUSceneData.h"
#include "RasterParams.h"

// Matches FQVertex on the CPU and R16G16B16A16_SNORM in the BLAS.
public struct FQVertex {
    public vector<int16_t, 4> position;
    public uint32_t tbn32;
    public half2 uv;
};
// Dynamic meshes retain the object-space position, including in the BLAS.
public struct FDynamicVertex {
    public float3 position;
    public uint32_t tbn32;
    public half2 uv;
};
public FDynamicVertex PackDynamicVertex(float3 position, float3 normal, float3 tangent, float bitangentSign, float2 uv)
{
    FDynamicVertex v;
    v.position = position;
    v.tbn32 = packTBN(normal, tangent, bitangentSign);
    v.uv = (half2)uv;
    return v;
}
public FDynamicVertex ExpandStaticVertex(FPositionFrame frame, FQVertex v)
{
    FDynamicVertex result;
    result.position = (float3(v.position.xyz) / 32767.0f) * frame.Extent() + frame.Center();
    result.tbn32 = v.tbn32;
    result.uv = v.uv;
    return result;
}
public void DecodeMeshVertex(FDynamicVertex v, out float3 position, out float3 normal, out float3 tangent,
                             out float bitangentSign, out float2 uv)
{
    position = v.position;
    unpackTBN(v.tbn32, normal, tangent, bitangentSign);
    uv = float2(v.uv);
}
public float2 FQDecodeUV1(uint packed) {
    return float2(packed & 65535u, packed >> 16) / 65535.0;
}
public struct MIndex {
    public uint8_t v0;
    public uint8_t v1;
    public uint8_t v2;
}

// Geometry kind (mesh/curve), ignoring feature flags.
public uint32_t GSInstanceType(GSInstance i) { return i.type & kGSInstanceTypeMask; }
// True when the instance's primitive data lives in the dynamic page pool (CPU- or GPU-authored).
public bool GSInstanceIsDynamic(GSInstance i) { return (i.type & uint32_t(GSInstanceFlagsBits.Dynamic)) != 0u; }
public bool LightmapReceiver(uint flags, GSInstance i)
{
    return (flags & uint(ViewFlagsBits.RasterLightmap)) && (i.type & uint(GSInstanceFlagsBits.LightmapReceiver));
}
public bool GSInstanceTransmits(GSInstance i) { return (i.type & uint(GSInstanceFlagsBits.Transmissive)) != 0; }
public RasterQueue ActiveRasterQueue(UBO view, GSInstance i)
{
    uint source = RasterQueueBit(i.rasterQueue);
    if (view.rasterDebugQueues != 0)
        return (view.rasterDebugQueues & source) != 0 ? RasterQueue::Opaque : RasterQueue::Count;
    return (view.rasterQueueMask & source) != 0 ? i.rasterQueue : RasterQueue::Opaque;
}
public struct FCurveDOTSVertex
{
    public half3 position;
    public half pad;
};
public uint32_t GSLightType(GSLight light) {
    return light.flags & kGSLightTypeMask;
}
public bool GSLightHasFlag(GSLight light, uint32_t flag) {
    return (light.flags & flag) != 0u;
}
public float ComputeLightProposalWeight(GSLight light) {
    float colorWeight = dot(abs(light.color), float3(1.0f / 3.0f));
    float radiometricWeight = max(0.0f, light.power) * colorWeight;
    uint type = GSLightType(light);
    if (type == kGSLightTypeDirectional)
        return radiometricWeight;
    if (type == kGSLightTypeEnvironment) {
        return radiometricWeight * light.params.y * Pi;
    }
    if (type == kGSLightTypePoint)
        return radiometricWeight * (4.0f * Pi);
    if (type == kGSLightTypeSpot) {
        float cosInner = clamp(max(light.params.y, light.params.z), -1.0f, 1.0f);
        float cosOuter = clamp(min(light.params.y, light.params.z), -1.0f, cosInner);
        float solidAngle = 2.0f * Pi * ((1.0f - cosInner) + (cosInner - cosOuter) / 5.0f);
        return radiometricWeight * solidAngle;
    }
    if (type == kGSLightTypeDisk || type == kGSLightTypeRect) {
        float area = type == kGSLightTypeDisk
            ? Pi * light.params.x * light.params.y
            : 4.0f * length(cross(light.dpdu, light.dpdv));
        float sides = GSLightHasFlag(light, uint32_t(GSLightFlagsBits.TwoSided)) ? 2.0f : 1.0f;
        return radiometricWeight * area * Pi * sides;
    }
    return 0.0f;
}
#include "RendererUBO.h"

// Culling and draw must use the same seam-split geometry. Ray queries, history and
// other views continue to address the original instance in GPUScene.
public GSLightmapBinding RasterMeshBinding(UBO view, GSInstance inst, uint instanceID)
{
    if (LightmapReceiver(view.dbgViewFlags, inst))
    {
        uint64_t addr = (uint64_t(view.lightmapBindingsHi) << 32) | view.lightmapBindingsLo;
        return Ptr<GSLightmapBinding, Access.Read, AddressSpace.Device>(addr)[instanceID - view.instances.offset];
    }
    GSLightmapBinding result;
    result.scaleOffset = float4(0, 0, -1, -1);
    result.primitiveOffset = inst.resourceOffset;
    return result;
}

public float3 SurfaceToCamera(UBO camera, float3 position)
{
    return camera.cameraProjection == uint32_t(CameraProjection::Orthographic)
        ? -camera.camDirection.xyz : normalize(camera.camPosition.xyz - position);
}

public bool SphereInView(UBO camera, float3 center, float radius)
{
    if (camera.cameraProjection == uint32_t(CameraProjection::Orthographic))
        return all(abs(center.xy) <= camera.cameraTanHalfFov + radius) && center.z - radius <= -camera.zNear;
    float4 planes = camera.projPlanes;
    return center.z - radius <= camera.zNear &&
           all(planes.yw * center.z >= abs(planes.xz * center.xy) - radius);
}


public struct V2F
{
    public float4 pos : SV_POSITION;
    public float3 normal : NORMAL;
    public float3 tangent : TANGENT;
    public float3 bitangent : BITANGENT;
    public float2 uv : TEXCOORD0;
    public float2 lightmapUV : TEXCOORD1;
    public uint32_t meshlet : ID;
    public uint32_t materialIndex : MATID;
    public uint32_t instanceID : INSTID;
    public float2 coverageOffset : COVERAGE;
};

// Shared vertex numbers give raster and ray queries the same phase on a surface,
// even when a meshlet reorders its triangles. Disjoint sheets have different phases.
public float2 CoverageVertexOffset(uint vertex)
{
    uint bits = hash(vertex);
    return float2(bits & 31u, (bits >> 16u) & 31u);
}

public float ApproximateMipLevelFromUVGradient(float2 uvDX, float2 uvDY, uint width, uint height)
{
    float2 textureSize = float2(float(max(width, 1u)), float(max(height, 1u)));
    float2 dx = uvDX * textureSize;
    float2 dy = uvDY * textureSize;
    float rho2 = max(dot(dx, dx), dot(dy, dy));
    return max(0.0f, 0.5f * log2(max(rho2, 1e-12f)));
}

public float3 VisualizeApproximateMipLevel(float mipLevel)
{
    // False-color over mip levels [0, 8]. Black/blue means sharp, yellow/red means coarse.
    float x = saturate(mipLevel / 8.0f);
    return saturate(float3(
        1.5f - abs(4.0f * x - 3.0f),
        1.5f - abs(4.0f * x - 2.0f),
        1.5f - abs(4.0f * x - 1.0f)));
}
