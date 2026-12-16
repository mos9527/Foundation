import IGPUScene;
#include "ICommon.slang"

uniform UBO globalParams;

ByteAddressBuffer instances;
ByteAddressBuffer primitive;
StructuredBuffer<uint> inMeshletCounter;
StructuredBuffer<uint2> inMeshletIndices; // (x: Meshlet ID, y: Instance ID)

struct MSGroup {
    GSInstance instance;
    GSMesh mesh;
    float4 lightmapST;
    uint32_t meshletID;
    FMeshlet meshlet;
}
groupshared MSGroup group;
// Each WG of mesh shader processes one meshlet
// Each thread in the WG processes zero, or more vertices/triangles
[outputtopology("triangle")]
[numthreads(kMeshWorkGroupSize, 1, 1)]
void main(
    uint2 gid: SV_GroupID,
    in uint tid: SV_GroupIndex,
    OutputVertices<V2F, 96> verts,
    OutputIndices<uint3, 96> triangles
) {
    uint drawID = dot(gid, uint2(kMeshIndirectPerDrawMeshlets, 1));
    if (drawID >= inMeshletCounter[0]) return;
    if (tid == 0){
        // Linear dispatch, grouped by kMeshIndirectPerDrawMeshlets
        uint2 indices = inMeshletIndices[drawID];
        group.meshletID = indices.x;
        group.instance = GSLoad<GSInstance>(instances, indices.y);
        GSLightmapBinding binding = RasterMeshBinding(globalParams, group.instance, indices.y);
        group.mesh = GSLoadPrimitive<GSMesh>(primitive, binding.primitiveOffset);
        group.lightmapST = binding.scaleOffset;
        group.meshlet = GSLoadPrimitive<FMeshlet>(primitive, group.mesh.meshlets.offset + group.meshletID * sizeof(FMeshlet));
    }
    GroupMemoryBarrierWithGroupSync();
    uint32_t vtxBase = group.mesh.meshletVtxOffset + group.meshlet.vtxOffset * sizeof(uint32_t);
    uint32_t vtxCount = group.meshlet.vtxCount;
    uint32_t triBase = group.mesh.meshletTriOffset + group.meshlet.triOffset * sizeof(uint8_t);
    uint32_t triCount = group.meshlet.triCount;
    // Each thread in the WG processes multiple vertices/triangles
    SetMeshOutputCounts(vtxCount, triCount);
    for (uint i = tid; i < vtxCount; i += kMeshWorkGroupSize) {
        uint ind = GSLoadPrimitive<uint32_t>(primitive, vtxBase + i * sizeof(uint32_t));
        FQVertex fq = GSLoadPrimitive<FQVertex>(primitive, group.mesh.vertices.offset + ind * sizeof(FQVertex));
        float3 position, normal, tangent;
        float2 uv;
        float bitangentSign;
        FQDecode(fq, position, normal, tangent, bitangentSign, uv);
        position = group.instance.rotation.rotate(position * group.instance.scale) + group.instance.transform;
        normal = normalize(group.instance.rotation.rotate(normal / group.instance.scale));
        tangent = normalize(group.instance.rotation.rotate(tangent * group.instance.scale));
        bitangentSign *= sign(group.instance.scale.x) * sign(group.instance.scale.y) * sign(group.instance.scale.z);
        V2F v2f;
        v2f.pos = mul(mul(globalParams.proj, globalParams.view), float4(position, 1.0));
        v2f.normal = normal;
        v2f.tangent = tangent;
        v2f.bitangent = cross(normal, tangent) * bitangentSign;
        v2f.bitangentSign = bitangentSign;
        v2f.uv = uv;
        v2f.lightmapUV = -1;
        if (group.lightmapST.x > 0)
        {
            uint uv1 = GSLoadPrimitive<uint>(primitive, group.mesh.uv1Offset + ind * sizeof(uint));
            v2f.lightmapUV = FQDecodeUV1(uv1) * group.lightmapST.xy + group.lightmapST.zw;
        }
        v2f.meshlet = group.mesh.meshletGlobalIndex + group.meshletID;
        v2f.materialIndex = group.instance.materialIndex;
        v2f.coverageOffset = CoverageVertexOffset(ind);
        v2f.instanceID = inMeshletIndices[drawID].y;
        verts[i] = v2f;
    }
    for (uint i = tid; i < triCount; i += kMeshWorkGroupSize) {
        MIndex tri = GSLoadPrimitive<MIndex>(primitive, triBase + i * sizeof(MIndex));
        triangles[i] = uint3(tri.v0, tri.v1, tri.v2);
    }
}
