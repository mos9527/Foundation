import IGPUScene;
import ICommon;
import IFlags;
import IHiZ;
import IMath;

[[SpecializationConstant]] int cullFlags;
uniform UBO globalParams;

RWStructuredBuffer<Atomic<uint>> outTasksCounter;
RWStructuredBuffer<MeshletTaskWork> outTasks;
ByteAddressBuffer instances;
ByteAddressBuffer primitive;
ByteAddressBuffer dynamicPrimitives;
RWStructuredBuffer<MeshletTaskDispatch> outTasksDispatch;

#ifdef RASTER_QUEUE
[[vk::push_constant]] RasterQueueCull pc;
RWStructuredBuffer<RasterQueueItem> queueItems;
RWStructuredBuffer<int> depthEvents;
#else
RWStructuredBuffer<Atomic<uint>> occludedInstancesCounter;
RWStructuredBuffer<uint> occludedInstances;
RWStructuredBuffer<MeshletTaskDispatch> occludedInstancesDispatch;
RWStructuredBuffer<uint> visibility;
#endif

SamplerState hizSampler;
Texture2D<float> hiz;

float3 pointToWorld(float3 point, GSInstance inst)
{
    return inst.rotation.rotate(point * inst.scale) + inst.transform;
}

bool projectAABB(GSMesh mesh, GSInstance inst, float4x4 viewProj, out float4 aabb, out float nearestDepth)
{
    float2 rectMin = float2(1.0f);
    float2 rectMax = float2(0.0f);
    nearestDepth = 0.0f;
    for (uint corner = 0; corner < 8; corner++) {
        float3 sign = float3((corner & 1) ? 1.0f : -1.0f,
                             (corner & 2) ? 1.0f : -1.0f,
                             (corner & 4) ? 1.0f : -1.0f);
        float3 world = pointToWorld(mesh.frame.Center() + sign * mesh.frame.Extent(), inst);
        float4 clip = mul(viewProj, float4(world, 1.0f));
        if (clip.w <= 0.0f || clip.z > clip.w)
            return false;
        float3 ndc = clip.xyz / clip.w;
        float2 uv = ndc.xy * float2(0.5f, -0.5f) + 0.5f;
        rectMin = min(rectMin, uv);
        rectMax = max(rectMax, uv);
        nearestDepth = max(nearestDepth, ndc.z);
    }
    aabb = float4(rectMin, rectMax);
    return true;
}

void growDispatch(uint slot, uint end)
{
    uint count = WaveActiveMax(end);
    if (WaveIsFirstLane()) {
        InterlockedMax(outTasksDispatch[slot].groupCountX, (count + kMeshWorkGroupSize - 1) / kMeshWorkGroupSize);
        InterlockedMax(outTasksDispatch[slot].groupCountY, min(count, kMeshWorkGroupSize));
        outTasksDispatch[slot].groupCountZ = 1;
    }
}

uint2 emitTasks(uint iid, uint meshletCount, bool clearVisibility)
{
    uint groups = alignUp(meshletCount, kMeshWorkGroupSize) / kMeshWorkGroupSize;
    uint taskIndex = outTasksCounter[0].add(groups);
    groups = min(groups, kMaxMeshletTaskWorkCount - min(taskIndex, kMaxMeshletTaskWorkCount));
    for (uint group = 0; group < groups; group++) {
        MeshletTaskWork task;
        task.instanceID = iid;
        task.numMeshlets = min(meshletCount - group * kMeshWorkGroupSize, kMeshWorkGroupSize);
        task.firstMeshlet = group * kMeshWorkGroupSize;
        outTasks[taskIndex + group] = task;
#ifndef RASTER_QUEUE
        if (clearVisibility) {
            visibility[(taskIndex + group) * 2] = 0u;
            visibility[(taskIndex + group) * 2 + 1] = 0u;
        }
#endif
    }
    growDispatch(0, min(taskIndex + groups, kMaxMeshletTaskWorkCount));
    return uint2(taskIndex, groups);
}

bool loadInstanceMesh(uint iid, out GSInstance inst, out GSMesh mesh)
{
    inst = GSLoad<GSInstance>(instances, iid);
    bool dynamic = GSInstanceIsDynamic(inst);
#ifdef RASTER_QUEUE
    if (uint(ActiveRasterQueue(globalParams, inst)) != pc.queueIndex)
        return false;
    if (GSInstanceType(inst) == kGSInstanceTypeCurve)
    {
        GSCurveSet curve = GSLoadPrimitive<GSCurveSet>(primitive, dynamicPrimitives, dynamic, inst.resourceOffset);
        mesh = {};
        mesh.indices = curve.indices;
        mesh.frame.x = float4(curve.boundsExtent.x, 0, 0, curve.boundsCenter.x);
        mesh.frame.y = float4(0, curve.boundsExtent.y, 0, curve.boundsCenter.y);
        mesh.frame.z = float4(0, 0, curve.boundsExtent.z, curve.boundsCenter.z);
    }
    else
#else
    if (GSInstanceType(inst) != kGSInstanceTypeMesh || ActiveRasterQueue(globalParams, inst) != RasterQueue::Opaque)
        return false;
#endif
    {
        GSLightmapBinding binding = RasterMeshBinding(globalParams, inst, iid);
        mesh = GSLoadPrimitive<GSMesh>(primitive, dynamicPrimitives, dynamic && binding.scaleOffset.x == 0,
                                       binding.primitiveOffset);
    }
    // Dynamic streams have no conservative deformation bounds.
    if (dynamic || !any(mesh.frame.Extent() > 0))
        return true;

    float3 worldCenter = pointToWorld(mesh.frame.Center(), inst);
    float3 viewCenter = mul(globalParams.view, float4(worldCenter, 1.0f)).xyz;
    float radius = length(mesh.frame.Extent()) * max(max(abs(inst.scale.x), abs(inst.scale.y)), abs(inst.scale.z));
    if ((cullFlags & uint32_t(CullFlagsBits.Frustum)) != 0 &&
        !SphereInView(globalParams, viewCenter, radius))
        return false;
    return true;
}

bool isOccluded(GSMesh mesh, GSInstance inst, float4x4 viewProj)
{
    float4 aabb;
    float nearestDepth;
    if (!projectAABB(mesh, inst, viewProj, aabb, nearestDepth))
        return false;
    float hizDepth = SampleHiZConservative(hiz, hizSampler, aabb,
                                           uint2(globalParams.fbWidth, globalParams.fbHeight),
                                           uint2(globalParams.hizWidth, globalParams.hizHeight),
                                           globalParams.hizLevels);
    return nearestDepth < hizDepth;
}

#ifdef RASTER_QUEUE
uint depthBin(float z)
{
    float u = globalParams.cameraProjection == uint(CameraProjection::Orthographic)
        ? (z - globalParams.zNear) / pc.adaptiveRange : log(1 + max(z, 0)) / log(1 + pc.adaptiveRange);
    return min(kOITDepthBins - 1, uint(kOITDepthBins * saturate(u)));
}

void queueInstance(uint iid, GSInstance inst, GSMesh mesh)
{
    bool bounded = !GSInstanceIsDynamic(inst) && any(mesh.frame.Extent() > 0);
    if (bounded && (cullFlags & uint(CullFlagsBits.Occlusion)) &&
        isOccluded(mesh, inst, mul(globalParams.proj, globalParams.view)))
        return;
    bool implicitMeshlets = GSInstanceIsDynamic(inst) || GSInstanceType(inst) == kGSInstanceTypeCurve;
    uint count = implicitMeshlets ? (mesh.indices.count + kImplicitMeshletIndices - 1) / kImplicitMeshletIndices
                                  : mesh.meshlets.count;
    uint2 range = emitTasks(iid, count, false);
    if (range.y == 0) return;
    float depth = -mul(globalParams.view, float4(pointToWorld(mesh.frame.Center(), inst), 1)).z;
    uint slot = outTasksCounter[1].add(1);
    RasterQueueItem item = {iid, range.x, range.y, depth, uint(inst.sortID >> 32), uint(inst.sortID), 0, 0};
    queueItems[slot] = item;
    growDispatch(1, slot + 1);

    if (pc.adaptiveRange > 0)
    {
        float3 axis = globalParams.view[2].xyz;
        float extent = dot(abs(inst.rotation.conjugate().rotate(axis) * inst.scale), mesh.frame.Extent());
        float start = globalParams.cameraProjection == uint(CameraProjection::Orthographic) ? globalParams.zNear : 0;
        if (bounded && (depth + extent < start || depth - extent > start + pc.adaptiveRange)) return;
        InterlockedAdd(depthEvents[bounded ? depthBin(depth - extent) : 0], 1);
        InterlockedAdd(depthEvents[bounded ? depthBin(depth + extent) + 1 : kOITDepthBins], -1);
    }
}
#endif

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint tid: SV_DispatchThreadID)
{
    if (tid >= globalParams.instances.count)
        return;
    uint iid = tid + globalParams.instances.offset;
    GSInstance inst;
    GSMesh mesh;
    if (!loadInstanceMesh(iid, inst, mesh))
        return;

#ifdef RASTER_QUEUE
    queueInstance(iid, inst, mesh);
#else
    if (GSInstanceIsDynamic(inst)) {
        emitTasks(iid, (mesh.indices.count + kImplicitMeshletIndices - 1) / kImplicitMeshletIndices, false);
        return;
    }

    if ((cullFlags & uint32_t(CullFlagsBits.Occlusion)) != 0 && globalParams.frameNumber > 0 &&
        isOccluded(mesh, inst, globalParams.previousViewProj)) {
        uint offset = occludedInstancesCounter[0].add(1);
        occludedInstances[offset] = iid;
        uint end = WaveActiveMax(offset + 1);
        if (WaveIsFirstLane()) {
            InterlockedMax(occludedInstancesDispatch[0].groupCountX,
                           (end + kMeshWorkGroupSize - 1) / kMeshWorkGroupSize);
            occludedInstancesDispatch[0].groupCountY = 1;
            occludedInstancesDispatch[0].groupCountZ = 1;
        }
        return;
    }

    emitTasks(iid, mesh.meshlets.count, false);
#endif
}

#ifndef RASTER_QUEUE
[shader("compute")]
[numthreads(64, 1, 1)]
void post(uint tid: SV_DispatchThreadID)
{
    if (tid >= occludedInstancesCounter[0].load())
        return;
    uint iid = occludedInstances[tid];
    GSInstance inst;
    GSMesh mesh;
    if (!loadInstanceMesh(iid, inst, mesh))
        return;

    float4x4 viewProj = mul(globalParams.proj, globalParams.view);
    if ((cullFlags & uint32_t(CullFlagsBits.Occlusion)) != 0 && isOccluded(mesh, inst, viewProj))
        return;
    emitTasks(iid, mesh.meshlets.count, true);
}
#endif
