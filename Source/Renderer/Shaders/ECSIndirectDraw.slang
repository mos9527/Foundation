import IGPUScene;
import ICommon;
import IRasterGlass;

struct DrawFilter { uint curve; uint glass; uint includeStaticMeshes; };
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
    if (GSInstanceType(inst) != filter.curve || (filter.curve == 0 && !dynamic && !filter.includeStaticMeshes))
        return;
    bool eligible = filter.glass != 0 ? GSInstanceTransmits(inst) && RasterGlassEnabled(globalParams)
                                      : DrawInOpaquePass(inst, globalParams);
    if (!eligible)
        return;

    uint count;
    if (filter.curve)
        count = GSLoadPrimitive<GSCurveSet>(primitive, dynamicPrimitives, dynamic, inst.resourceOffset).indices.count;
    else
        count = GSLoadPrimitive<GSMesh>(primitive, dynamicPrimitives, dynamic, inst.resourceOffset).indices.count;
    uint draw = outDrawCount[0].add(1);
    outDrawCmds[draw] = {count, 1u, 0u, 0u};
    outDrawInstanceIDs[draw] = iid;
}
