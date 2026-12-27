import IGPUScene;
import ICommon;
import IFlags;
import IGPUMesh;

uniform UBO globalParams;

ByteAddressBuffer instances;
ByteAddressBuffer materials;
ByteAddressBuffer primitive;
ByteAddressBuffer dynamicPrimitives;
StructuredBuffer<uint> inMeshletCounter;
StructuredBuffer<uint2> inMeshletIndices; // (x: Meshlet ID, y: Instance ID)

struct MSGroup {
    GSInstance instance;
    FPositionFrame frame;
    uint vertexBase, indexBase, triangleBase, uv1Offset;
    uint vertexCount, triangleCount;
    float4 lightmapST;
    uint meshletID, instanceID;
    GSCullMode cullMode;
}
struct PrimitiveOutput {
    bool culled : SV_CullPrimitive;
#ifdef RASTER_QUEUE
    uint id : SV_PrimitiveID;
#endif
};
groupshared MSGroup group;
groupshared float3 clipXYW[kImplicitMeshletIndices];

// Each WG of mesh shader processes one meshlet
// Each thread in the WG processes zero, or more vertices/triangles
[outputtopology("triangle")]
[numthreads(kMeshWorkGroupSize, 1, 1)]
void main(
    uint2 gid: SV_GroupID,
    in uint tid: SV_GroupIndex,
    OutputVertices<V2F, kImplicitMeshletIndices> verts,
    OutputPrimitives<PrimitiveOutput, 96> primitives,
    OutputIndices<uint3, 96> triangles
) {
    uint drawID = dot(gid, uint2(1, kMeshIndirectPerDrawMeshlets));
    if (drawID >= min(inMeshletCounter[0], kMaxMeshletCount)) return;
    if (tid == 0) {
        uint2 indices = inMeshletIndices[drawID];
        group.instanceID = indices.y;
        group.instance = GSLoad<GSInstance>(instances, indices.y);
        group.cullMode = GSCullMode::None;
        if (globalParams.rasterFaceCulling != 0) {
            uint material = globalParams.materials.offset + group.instance.materialIndex;
            group.cullMode = GSLoad<GSMaterial>(materials, material).cullMode;
        }
        GSLightmapBinding binding = RasterMeshBinding(globalParams, group.instance, indices.y);
        group.lightmapST = binding.scaleOffset;
        bool dynamic = GSInstanceIsDynamic(group.instance);
        GSMesh mesh;
        bool implicitMeshlets = dynamic;
#ifdef RASTER_QUEUE
        if (GSInstanceType(group.instance) == kGSInstanceTypeCurve) {
            GSCurveSet curve = GSLoadPrimitive<GSCurveSet>(primitive, dynamicPrimitives, dynamic,
                                                          group.instance.resourceOffset);
            group.cullMode = GSCullMode::None;
            group.lightmapST = 0;
            implicitMeshlets = true;
            mesh = {};
            mesh.indices.count = curve.indices.count;
        } else
#endif
            mesh = GSLoadPrimitive<GSMesh>(primitive, dynamicPrimitives, dynamic && binding.scaleOffset.x == 0,
                                          binding.primitiveOffset);
        group.frame = mesh.frame;
        group.vertexBase = mesh.vertices.offset;
        group.uv1Offset = mesh.uv1Offset;
        group.meshletID = mesh.meshletGlobalIndex + indices.x;
        if (implicitMeshlets) {
            // One output vertex per index. The last group may contain fewer than 32 triangles.
            uint first = indices.x * kImplicitMeshletIndices;
            group.indexBase = mesh.indices.offset + first * sizeof(uint);
            group.vertexCount = min(kImplicitMeshletIndices, mesh.indices.count - first);
            group.triangleCount = group.vertexCount / 3;
            group.triangleBase = 0;
        } else {
            FMeshlet m = GSLoadPrimitive<FMeshlet>(primitive, mesh.meshlets.offset + indices.x * sizeof(FMeshlet));
            group.indexBase = mesh.meshletVtxOffset + m.vtxOffset * sizeof(uint);
            group.triangleBase = mesh.meshletTriOffset + m.triOffset;
            group.vertexCount = m.vtxCount;
            group.triangleCount = m.triCount;
        }
    }
    GroupMemoryBarrierWithGroupSync();
    bool dynamic = GSInstanceIsDynamic(group.instance);
    bool curve = GSInstanceType(group.instance) == kGSInstanceTypeCurve;
    bool dynamicPages = dynamic && group.lightmapST.x == 0;
    SetMeshOutputCounts(group.vertexCount, group.triangleCount);
    for (uint i = tid; i < group.vertexCount; i += kMeshWorkGroupSize) {
        uint ind;
        float3 position, normal, tangent;
        float2 uv;
        float bitangentSign;
#ifdef RASTER_QUEUE
        if (curve) {
            float3 b;
            ind = GSLoadCurveVertex(primitive, dynamicPrimitives, group.instance,
                                    group.meshletID * kImplicitMeshletIndices + i, position, normal, tangent, b, uv);
            bitangentSign = sign(dot(cross(normal, tangent), b));
        } else
#endif
        {
            ind = GSLoadPrimitive<uint>(primitive, dynamicPrimitives, dynamicPages, group.indexBase + i * sizeof(uint));
            FDynamicVertex v;
            if (dynamicPages)
                v = GSLoadMeshVertex(dynamicPrimitives, true, group.vertexBase, ind, group.frame);
            else
                v = GSLoadMeshVertex(primitive, false, group.vertexBase, ind, group.frame);
            DecodeMeshVertex(v, position, normal, tangent, bitangentSign, uv);
        }
        position = group.instance.rotation.rotate(position * group.instance.scale) + group.instance.transform;
        normal = normalize(group.instance.rotation.rotate(normal / group.instance.scale));
        tangent = normalize(group.instance.rotation.rotate(tangent * group.instance.scale));
        bitangentSign *= sign(group.instance.scale.x) * sign(group.instance.scale.y) * sign(group.instance.scale.z);
        V2F v2f;
        v2f.pos = mul(mul(globalParams.proj, globalParams.view), float4(position, 1.0));
        v2f.normal = normal;
        v2f.tangent = tangent;
        v2f.bitangent = cross(normal, tangent) * bitangentSign;
        v2f.uv = uv;
        v2f.lightmapUV = -1;
        if (group.lightmapST.x > 0)
        {
            uint uv1 = GSLoadPrimitive<uint>(primitive, group.uv1Offset + ind * sizeof(uint));
            v2f.lightmapUV = FQDecodeUV1(uv1) * group.lightmapST.xy + group.lightmapST.zw;
        }
        v2f.meshlet = group.meshletID;
        v2f.materialIndex = group.instance.materialIndex;
        v2f.coverageOffset = CoverageVertexOffset(ind);
        v2f.instanceID = group.instanceID;
        if (group.cullMode != GSCullMode::None)
            clipXYW[i] = v2f.pos.xyw;
        verts[i] = v2f;
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint i = tid; i < group.triangleCount; i += kMeshWorkGroupSize) {
        uint3 corners = i * 3 + uint3(0, 1, 2);
        if (!dynamic && !curve) {
            MIndex tri = GSLoadPrimitive<MIndex>(primitive, group.triangleBase + i * sizeof(MIndex));
            corners = uint3(tri.v0, tri.v1, tri.v2);
        }
        bool culled = false;
        if (group.cullMode != GSCullMode::None) {
            // CCW with a flipped Vulkan viewport. The homogeneous determinant avoids
            // dividing by w, including for triangles crossing the eye plane.
            float area = dot(clipXYW[corners.x], cross(clipXYW[corners.y], clipXYW[corners.z]));
            bool front = area > 0.0f;
            culled = group.cullMode == GSCullMode::Front ? front : !front;
        }
        primitives[i].culled = culled;
#ifdef RASTER_QUEUE
        primitives[i].id = 96 * group.meshletID + i;
#endif
        triangles[i] = corners;
    }
}
