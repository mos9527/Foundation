import ICommon;
import IFlags;
import IGPUScene;

ByteAddressBuffer dynamicPrimitives;
[[vk::push_constant]] GSHistoryCapture pc;

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint id : SV_DispatchThreadID)
{
    if (id == 0u)
        GSStorePrimitive<uint>(dynamicPrimitives, pc.destination, uint(pc.state));
    if (pc.state != GSGeometryHistoryState.Captured)
        return;
    uint positions = pc.destination + 4u;
    const uint stride = 65535u * 64u;
    if (pc.leafCount == 0u)
    {
        for (uint i = id; i < pc.vertexCount; i += stride)
        {
            float3 p = GSLoadPrimitive<float3>(dynamicPrimitives, pc.vertices + i * pc.vertexStride);
            GSStorePrimitive<float3>(dynamicPrimitives, positions + i * sizeof(float3), p);
        }
        return;
    }
    for (uint i = id; i < pc.vertexCount; i += stride)
    {
        uint2 p = GSLoadPrimitive<uint2>(dynamicPrimitives, pc.vertices + i * pc.vertexStride);
        GSStorePrimitive<uint2>(dynamicPrimitives, positions + i * 8u, p);
    }
    uint leaves = positions + pc.vertexCount * 8u;
    for (uint i = id; i < pc.leafCount; i += stride)
    {
        FCurveLeaf leaf = GSLoadPrimitive<FCurveLeaf>(dynamicPrimitives, pc.leaves + i * sizeof(FCurveLeaf));
        GSStorePrimitive<FCurveLeaf>(dynamicPrimitives, leaves + i * sizeof(FCurveLeaf), leaf);
    }
}
