import IGPUScene;
import IGPUMesh;
import ICommon;

uniform UBO globalParams;
ByteAddressBuffer instances;
ByteAddressBuffer primitive;
ByteAddressBuffer dynamicPrimitives;
StructuredBuffer<uint> drawInstanceIDs;

[shader("vertex")]
V2F main(uint vertexID: SV_VertexID, uint drawID: SV_DrawIndex)
{
    uint instanceID = drawInstanceIDs[drawID];
    GSInstance inst = GSLoad<GSInstance>(instances, instanceID);
    V2F v2f;
    float3 p, n, t, b;
    uint index = GSLoadCurveVertex(primitive, dynamicPrimitives, inst, vertexID, p, n, t, b, v2f.uv);
    float3 position = inst.rotation.rotate(p * inst.scale) + inst.transform;
    v2f.pos = mul(mul(globalParams.proj, globalParams.view), float4(position, 1.0));
    v2f.normal = normalize(inst.rotation.rotate(n / inst.scale));
    v2f.tangent = normalize(inst.rotation.rotate(t * inst.scale));
    v2f.bitangent = normalize(inst.rotation.rotate(b * inst.scale));
    v2f.lightmapUV = -1;
    v2f.meshlet = ~0u; // Curves use radial normals and have no triangle meshlet.
    v2f.materialIndex = inst.materialIndex;
    v2f.coverageOffset = CoverageVertexOffset(index);
    v2f.instanceID = instanceID;
    return v2f;
}
