import IGPUScene;
import ICommon;
import IFlags;
import IHiZ;
import IMath;
[[SpecializationConstant]] int cullFlags;
uniform UBO globalParams;

ByteAddressBuffer primitive;
ByteAddressBuffer instances;

RWStructuredBuffer<uint> visibility;

StructuredBuffer<uint> inTasksCounter;
StructuredBuffer<MeshletTaskWork> inTasks;

// vvv Cleared before dispatch
RWStructuredBuffer<Atomic<uint>> outMeshletCounter;
RWStructuredBuffer<uint> outMeshletIndices; // Task lane, one range each for solid and masked draws.
// vvv Cleared before dispatch
RWStructuredBuffer<MeshletTaskDispatch> outMeshletDispatches;

SamplerState hizSampler;
Texture2D<float> hiz;

// Model to view space
float3 pointToView(float3 point, GSInstance inst, float4x4 view) {
    float3 worldPos = inst.rotation.rotate(point * inst.scale) + inst.transform;
    return mul(view, float4(worldPos, 1.0)).xyz;
}

float projErrorSimple(float error, float3 center /* view */, float radius /* scaled */, float P11, float zNear) {
    float d = globalParams.cameraProjection == uint32_t(CameraProjection::Orthographic) ? 1.0f : max(length(center) - radius, zNear);
    return error / d * abs(P11) * 0.5f;
}
// 2D Polyhedral Bounds of a Clipped, Perspective-Projected 3D Sphere. Michael Mara, Morgan McGuire. 2013
// Returns (x1, y1, x2, y2) in UV space [0,1] from OpenGL NDC space
bool projSphereAABB(float3 c /* view */, float r /* scaled */, float P00, float P11, float zNear, out float4 aabb)
{
    if (globalParams.cameraProjection == uint32_t(CameraProjection::Orthographic))
    {
        float2 centerUV = c.xy * float2(P00, -P11) * 0.5f + 0.5f;
        float2 radiusUV = r * float2(P00, P11) * 0.5f;
        aabb = float4(centerUV - radiusUV, centerUV + radiusUV);
        return c.z + r < -zNear;
    }
    // f = 1 / tan(fovY / 2), a = aspect ratio
    // P00 = f/a, P11 = f
	if (c.z + r > -zNear) { // clipping near plane
		aabb = float4(0.0f);
		return false;
	}

	float3 cr = c * r;
	float czr2 = c.z * c.z - r * r;

	float vx = sqrt(c.x * c.x + czr2);
	float minx = (vx * c.x - cr.z) / (vx * c.z + cr.x);
	float maxx = (vx * c.x + cr.z) / (vx * c.z - cr.x);

	float vy = sqrt(c.y * c.y + czr2);
	float miny = (vy * c.y - cr.z) / (vy * c.z + cr.y);
	float maxy = (vy * c.y + cr.z) / (vy * c.z - cr.y);

	aabb = float4(minx * P00, miny * P11, maxx * P00, maxy * P11);
	aabb = aabb.zyxw * float4(-0.5f, 0.5f, -0.5f, 0.5f) + float4(0.5f); // OGL clip space -> uv space

	return true;
}

void submitMeshlet(bool draw, uint taskLane, uint bucket)
{
    uint waveDrawCount = WaveActiveCountBits(draw);
    if (waveDrawCount > 0){
        uint waveMeshletOffset = 0;
        if (WaveIsFirstLane())
            waveMeshletOffset = outMeshletCounter[bucket].add(waveDrawCount);
        waveMeshletOffset = WaveActiveMax(waveMeshletOffset);
        // EMSBasic flattens the rows of this indirect dispatch.
        uint waveMeshletCount = min(waveMeshletOffset + waveDrawCount, kMaxMeshletCount);
        if (WaveIsFirstLane()){
            uint groupCountX = min(waveMeshletCount, kMeshIndirectPerDrawMeshlets);
            uint groupCountY = (waveMeshletCount + kMeshIndirectPerDrawMeshlets - 1) / kMeshIndirectPerDrawMeshlets;
            InterlockedMax(outMeshletDispatches[bucket].groupCountX, groupCountX);
            InterlockedMax(outMeshletDispatches[bucket].groupCountY, groupCountY);
            outMeshletDispatches[bucket].groupCountZ = 1;
        }
        if (draw) {
            // Output the visible meshlet
            uint pos = WavePrefixCountBits(draw);
            uint outPos = waveMeshletOffset + pos;
            if (outPos < kMaxMeshletCount)
                outMeshletIndices[bucket * kMaxMeshletCount + outPos] = taskLane;
        }
    }
}

bool meshletVisible(GSInstance inst, MeshletTaskWork work, uint meshletID, uint meshletGlobalID) {
    const bool early = (cullFlags & uint32_t(CullFlagsBits.StageEarly)) != 0;
    const bool late = (cullFlags & uint32_t(CullFlagsBits.StageLate)) != 0;
    const bool cullFrustum = (cullFlags & uint32_t(CullFlagsBits.Frustum)) != 0;
    const bool cullOcclusion = (cullFlags & uint32_t(CullFlagsBits.Occlusion)) != 0;
    if (GSInstanceIsDynamic(inst) || GSInstanceType(inst) == kGSInstanceTypeCurve)
        return !late;
    GSMesh mesh = GSLoadPrimitive<GSMesh>(primitive, RasterMeshBinding(globalParams, inst, work.instanceID).primitiveOffset);
    float scale = max(max(abs(inst.scale.x), abs(inst.scale.y)), abs(inst.scale.z));
    // -- LOD selection --
    // Always runs - and deterministic regardless of cullFlags
    bool valid = false;
    float3 viewCenter;
    float radius;
    FMeshlet meshlet;
    {
        FLODGroup group;
        if (meshletID < mesh.meshlets.count) {
            meshlet = GSLoadPrimitive<FMeshlet>(primitive, mesh.meshlets.offset + meshletID * sizeof(FMeshlet));
            // View-dependent culling
            group = GSLoadPrimitive<FLODGroup>(primitive, mesh.groups.offset + meshlet.group * sizeof(FLODGroup));
            viewCenter = pointToView(group.center, inst, globalParams.view);
            float selfError = projErrorSimple(group.error * scale, viewCenter, group.radius * scale, globalParams.proj[1][1], globalParams.zNear);
            // Remember - we take the upper_bound of the acceptable clusters
            // where it's the *first* LOD that exceeds the error threshold
            valid = selfError > globalParams.lodThreshold;
            if (meshlet.refined != ~0u){
                group = GSLoadPrimitive<FLODGroup>(primitive, mesh.groups.offset + meshlet.refined * sizeof(FLODGroup));
                viewCenter = pointToView(group.center, inst, globalParams.view);
                float refError = projErrorSimple(group.error * scale, viewCenter, group.radius * scale, globalParams.proj[1][1], globalParams.zNear);
                // The refined ones exceeds it too - impossible unless it's closer to
                // the actual upper bound. So cull ourselves.
                valid &= refError <= globalParams.lodThreshold;
            }
        }
    }
    if (valid) {
        viewCenter = pointToView(meshlet.centerRadius.xyz, inst, globalParams.view);
        radius = meshlet.centerRadius.w * scale;
    }
    bool draw = valid;
    // -- Frustum Cull --
    if (cullFrustum && draw) {
        draw &= SphereInView(globalParams, viewCenter, radius);
    }
    // The opaque stages use previous/early Hi-Z. Post-opaque queues use final Hi-Z once.
    if (cullOcclusion && draw && (!early || globalParams.frameNumber != 0)) {
        float4 aabb; // x1, y1, x2, y2 in UV
        bool occluded = false;
        if (projSphereAABB(viewCenter, radius, globalParams.proj[0][0], globalParams.proj[1][1], globalParams.zNear, aabb)) {
            // ^^^ Lets anything clipping the near plane pass
            float dMax = SampleHiZConservative(hiz, hizSampler, aabb,
                                               uint2(globalParams.fbWidth, globalParams.fbHeight),
                                               uint2(globalParams.hizWidth, globalParams.hizHeight),
                                               globalParams.hizLevels);
            // View space depth *decreases* with distance
            float viewDepth = viewCenter.z + radius;
            float4 clip = mul(globalParams.proj, float4(0, 0, viewDepth, 1));
            float d = clip.z / clip.w;
            occluded = d < dMax;
        }
        draw = !occluded;
        if (late)
            draw &= (visibility[meshletGlobalID / 32] & (1u << (meshletGlobalID % 32))) == 0;
    }
    return draw;
}

#ifdef RASTER_QUEUE
groupshared uint mask[2];
#endif

[shader("compute")]
[numthreads(kMeshWorkGroupSize, 1, 1)]
void main(uint groupIndex: SV_GroupIndex, uint2 groupID: SV_GroupID)
{
    uint dispatchIndex = dot(groupID, uint2(kMeshWorkGroupSize, 1));
    if (dispatchIndex >= min(inTasksCounter[0], kMaxMeshletTaskWorkCount)) return;
    MeshletTaskWork work = inTasks[dispatchIndex];
    GSInstance inst = GSLoad<GSInstance>(instances, work.instanceID);
    uint meshletID = work.firstMeshlet + groupIndex;
    uint meshletGlobalID = dispatchIndex * kMeshWorkGroupSize + groupIndex;
#ifdef RASTER_QUEUE
    if (groupIndex < 2) mask[groupIndex] = 0;
    GroupMemoryBarrierWithGroupSync();
    if (groupIndex < work.numMeshlets && meshletVisible(inst, work, meshletID, meshletGlobalID))
        InterlockedOr(mask[groupIndex / 32], 1u << (groupIndex % 32));
    GroupMemoryBarrierWithGroupSync();
    if (groupIndex < 2) visibility[dispatchIndex * 2 + groupIndex] = mask[groupIndex];
#else
    if (groupIndex >= work.numMeshlets) return;
    bool draw = meshletVisible(inst, work, meshletID, meshletGlobalID);
    // Commit to visibility buffer for the late
    if ((cullFlags & uint(CullFlagsBits.Occlusion)) && (cullFlags & uint(CullFlagsBits.StageEarly))) {
        if (draw)
            InterlockedOr(visibility[meshletGlobalID / 32], 1u << (meshletGlobalID % 32));
        else
            InterlockedAnd(visibility[meshletGlobalID / 32], ~(1u << (meshletGlobalID % 32)));
    }
    // One instance per task, so the whole wave appends to the same range.
    uint bucket = (inst.type & uint(GSInstanceFlagsBits.Alpha)) != 0 ? 1u : 0u;
    submitMeshlet(draw, meshletGlobalID, bucket);
#endif
}
