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

RWStructuredBuffer<Atomic<uint>> occludedInstancesCounter;
RWStructuredBuffer<uint> occludedInstances;
RWStructuredBuffer<MeshletTaskDispatch> occludedInstancesDispatch;
RWStructuredBuffer<uint> visibility;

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
        float3 world = pointToWorld(mesh.boundsCenter + sign * mesh.boundsExtent, inst);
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

void emitTasks(uint iid, uint meshletCount, bool clearVisibility)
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
        if (clearVisibility) {
            visibility[(taskIndex + group) * 2] = 0u;
            visibility[(taskIndex + group) * 2 + 1] = 0u;
        }
    }
    uint groupIndex = min(WaveActiveMax(taskIndex + groups), kMaxMeshletTaskWorkCount);
    if (WaveIsFirstLane()) {
        uint groupX = (groupIndex + kMeshWorkGroupSize - 1) / kMeshWorkGroupSize;
        uint groupY = min(groupIndex, kMeshWorkGroupSize);
        InterlockedMax(outTasksDispatch[0].groupCountX, groupX);
        InterlockedMax(outTasksDispatch[0].groupCountY, groupY);
        outTasksDispatch[0].groupCountZ = 1;
    }
}

bool loadInstanceMesh(uint iid, out GSInstance inst, out GSMesh mesh)
{
    inst = GSLoad<GSInstance>(instances, iid);
    if (GSInstanceType(inst) != kGSInstanceTypeMesh || GSForwardBlend(globalParams, inst))
        return false;
    GSLightmapBinding binding = RasterMeshBinding(globalParams, inst, iid);
    bool dynamic = GSInstanceIsDynamic(inst);
    mesh = GSLoadPrimitive<GSMesh>(primitive, dynamicPrimitives, dynamic && binding.scaleOffset.x == 0,
                                   binding.primitiveOffset);
    // Dynamic streams have no conservative deformation bounds.
    if (dynamic)
        return true;

    float3 worldCenter = pointToWorld(mesh.boundsCenter, inst);
    float3 viewCenter = mul(globalParams.view, float4(worldCenter, 1.0f)).xyz;
    float radius = length(mesh.boundsExtent) * max(max(abs(inst.scale.x), abs(inst.scale.y)), abs(inst.scale.z));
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
}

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
