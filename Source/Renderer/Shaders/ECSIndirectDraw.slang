import IGPUScene;
import ICommon;

struct DrawFilter { uint curve; uint includeStaticMeshes; };
[[vk::push_constant]] ConstantBuffer<DrawFilter> filter;
uniform UBO globalParams;
ByteAddressBuffer instances, primitive, dynamicPrimitives;
RWStructuredBuffer<DrawIndirectCommand> outDrawCmds;
RWStructuredBuffer<uint> outDrawInstanceIDs;
RWStructuredBuffer<Atomic<uint>> outDrawCount;

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint tid : SV_DispatchThreadID)
{
    if (tid >= globalParams.instances.count)
        return;
    uint iid = globalParams.instances.offset + tid;
    GSInstance inst = GSLoad<GSInstance>(instances, iid);
    bool dynamic = GSInstanceIsDynamic(inst);
    if (GSForwardBlend(globalParams, inst) || GSInstanceType(inst) != filter.curve ||
        (filter.curve == 0 && !dynamic && !filter.includeStaticMeshes))
        return;
    uint count;
    if (filter.curve)
        count = GSLoadPrimitive<GSCurveSet>(primitive, dynamicPrimitives, dynamic, inst.resourceOffset).indices.count;
    else
    {
        GSLightmapBinding binding = RasterMeshBinding(globalParams, inst, iid);
        count = GSLoadPrimitive<GSMesh>(primitive, dynamicPrimitives, dynamic && binding.scaleOffset.x == 0,
                                        binding.primitiveOffset).indices.count;
    }
    uint draw = outDrawCount[0].add(1);
    outDrawCmds[draw] = {count, 1u, 0u, 0u};
    outDrawInstanceIDs[draw] = iid;
}
