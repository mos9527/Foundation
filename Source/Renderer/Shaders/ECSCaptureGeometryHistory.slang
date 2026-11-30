import ICommon;
import IFlags;
import IGPUScene;

ByteAddressBuffer dynamicPrimitives;
struct Capture
{
    uint vertices, vertexCount, vertexStride;
    uint leaves, leafCount;
    uint destination, state;
};
[[vk::push_constant]] Capture pc;

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint id : SV_DispatchThreadID)
{
    if (id == 0u)
        GSStorePrimitive<uint>(dynamicPrimitives, pc.destination, pc.state);
    if (pc.state != uint(GSGeometryHistoryState.Captured))
        return;
    uint positions = pc.destination + 4u;
    const uint stride = 65535u * 64u;
    for (uint i = id; i < pc.vertexCount; i += stride)
    {
        half4 p = GSLoadPrimitive<half4>(dynamicPrimitives, pc.vertices + i * pc.vertexStride);
        GSStorePrimitive<half4>(dynamicPrimitives, positions + i * 8u, p);
    }
    uint leaves = positions + pc.vertexCount * 8u;
    for (uint i = id; i < pc.leafCount; i += stride)
    {
        FCurveLeaf leaf = GSLoadPrimitive<FCurveLeaf>(dynamicPrimitives, pc.leaves + i * sizeof(FCurveLeaf));
        GSStorePrimitive<FCurveLeaf>(dynamicPrimitives, leaves + i * sizeof(FCurveLeaf), leaf);
    }
}
