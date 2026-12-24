import IGPUScene;
import ICommon;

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
    if (GSInstanceType(inst) != kGSInstanceTypeCurve || ActiveRasterQueue(globalParams, inst) != RasterQueue::Opaque)
        return;
    uint count = GSLoadPrimitive<GSCurveSet>(primitive, dynamicPrimitives, GSInstanceIsDynamic(inst),
                                             inst.resourceOffset).indices.count;
    uint draw = outDrawCount[0].add(1);
    outDrawCmds[draw] = {count, 1u, 0u, 0u};
    outDrawInstanceIDs[draw] = iid;
}
