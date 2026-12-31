// Camera-independent Lambertian path tracer with stage-specialized probe kernels.
#include "IPathTracing.slang"
import IScreenSpace;
import ITransmission;

// Matches Batch::Mode in ProbeBake.cpp.
static const uint ProbeGeometryMode = 1;
static const uint ProbeSnapshotMode = 4;
static const uint ProbeMeasureMode = 5;
static const uint ProbePlacementMode = 8;
static const uint ProbeReflectionMode = 9;
static const uint ProbeCellsMode = 10;
static const uint ProbePilotMode = 11;
static const uint ProbeFacesMode = 12;
static const uint ProbeSurfacesMode = 13;

struct ProbeBatch
{
    uint firstSample, batchSize, totalSamples, bounces;
    uint seed, mode, stride, prt;
    float3 center;
    float halfArc;
    float3 tangent;
    uint sun;
    uint cacheSlots;
    float invCellSize;
    uint lightBVH, debug, origins, perProbe;
    uint skyLips, emissiveReceivers;
    uint taskBase, roundIndex, minSamples;
    float targetRSE;
    uint legacyStop, queueBase, queueStride, resultBase;
};
[[vk::push_constant]] ProbeBatch batch;
StructuredBuffer<uint> contributors;
struct ProbeTask { float3 position; uint id; uint first, count, origins, placementScale; };
StructuredBuffer<ProbeTask> tasks;
RWStructuredBuffer<float4> probeSums;
RWStructuredBuffer<float4> probeAccum;
RWStructuredBuffer<uint> gatherQueue;

#include "IBakeLighting.h"

uint ColumnCount() { return batch.sun ? 10 : (batch.prt ? 5 : 1); }

// Adaptive training needs the moment even without editor diagnostics.
uint StatsCount() { return max(batch.debug, uint(batch.origins != 0)) + 2 * batch.perProbe; }

bool BakePRT() { return batch.prt != 0; }

// Keep the five response directions in sync with FProbeVolume::SunDirection.
float3 ProbeSunDirection(uint slot)
{
    float theta = (float(slot) * .5f - 1.f) * batch.halfArc;
    float c = cos(theta), s = sin(theta);
    float3 d = batch.center;
    if (batch.prt == 2u)
        return -float3(c * d.x - s * d.z, d.y, s * d.x + c * d.z);
    return -(c * d + s * batch.tangent);
}

#if defined(PROBE_STAGE_SETUP) || defined(PROBE_STAGE_RECEIVER)
#include "../../Resource/MeshTopology.h"

// Orient the receiver and return its inside vote. Only a full vote is a
// possible solid exit. GetHitState already accounts for mirrored instances.
float ProbeReceiverSide(HitPayload hit, GSInstance inst, float3 d, inout HitState h)
{
    uint offset = contributors[hit.instance];
    MeshShell shell = MeshShell::Closed; // Preserve the original test for uncooked geometry.
    if (offset != ~0u)
    {
        uint word = contributors[offset + hit.primitive / 16];
        shell = MeshShell((word >> (2 * (hit.primitive % 16))) & 3);
    }
    bool solid = shell == MeshShell::Closed || shell == MeshShell::Inverted;
    bool flip = shell == MeshShell::Inverted;
    if (!solid)
    {
        bool twoSided = (inst.type & uint(GSInstanceFlagsBits.DoubleSided)) != 0;
        flip = twoSided ? dot(h.geometryNormal, d) > 0 : (inst.type & uint(GSInstanceFlagsBits.CullFront)) != 0;
    }
    if (flip)
    {
        h.geometryNormal = -h.geometryNormal;
        h.normal = -h.normal;
    }
    // Open one-sided backs alone cannot exceed the strict majority threshold.
    return dot(h.geometryNormal, d) > 0 ? (solid ? 1.f : .5f) : 0.f;
}
#endif

#if defined(PROBE_STAGE_SETUP)
#include "ProbeSegment.h"

// Measure nearby emission at a receiving surface. The cosine sample also works
// when emissive meshes are not registered for explicit light sampling.
float4 PlacementReceiver(GSMaterial material, HitState h, float range, PCG visibilityRng)
{
    PCG rng = visibilityRng;
    float3 origin = OffsetRay(h.position, h.geometryNormal);
    float3 light = 0;
    if (globalParams.emissiveClusters.count && rng.sample() < .75f)
        light = ProbeDirect(origin, h.geometryNormal, rng, range);
    else
    {
        float3 d = quatRotateToZ(h.geometryNormal).conjugate().rotate(SampleCosineHemisphere(rng.sample2D()));
        HitPayload hit;
        if (ProbeTraceRay(origin, d, range, rng, hit))
        {
            GSInstance inst = LoadSceneInstance(hit.instance);
            if (any(LoadMaterial(inst.materialIndex).emissiveFactor > 0))
            {
                HitState source = GetHitState(inst.resourceOffset, hit.primitive, hit.bary, inst, origin, d, hit.hitT);
                light = EvaluateClusterEmission(hit.instance, source.uv, float3(0, 0, -dot(source.geometryNormal, d))) *
                    saturate(1 - hit.hitT / range);
            }
        }
    }
    if (!any(light > 0)) return 0;
    float3 reflected = light * ProbeDiffuseAlbedo(material, h.uv);
    if (material.transmissionFactor > 0)
        reflected *= 1 - SampleMaterialTransmission(globalParams, material, h.uv, gTexSampler);
    float signal = max(reflected.x, max(reflected.y, reflected.z));
    return float4(origin, signal / (signal + .025));
}

bool IsLipReceiver(float3 point, float3 normal, float maxDistance, HitPayload hit)
{
    if (hit.hitT > maxDistance) return false;
    GSInstance inst = LoadSceneInstance(hit.instance);
    HitState h = GetHitState(inst.resourceOffset, hit.primitive, hit.bary, inst, point, -normal, hit.hitT);
    ProbeReceiverSide(hit, inst, -normal, h);
    return dot(h.geometryNormal, normal) > .85;
}

float4 LipVote(float3 point, float3 normal, float3 inward, float inset, float maxDistance, PCG rng)
{
    HitPayload hit;
    float3 candidate = point + inward * inset;
    if (!ProbeTraceRay(point, inward, inset, rng, hit) &&
        ProbeTraceRay(candidate, -normal, maxDistance, rng, hit) &&
        IsLipReceiver(candidate, normal, maxDistance, hit))
        point = candidate;
    return float4(point, 1);
}

void FindSkyLips(HitState h, float range, uint lane, PCG rng, out float4 nearLip, out float4 farLip)
{
    nearLip = farLip = 0;
    float3 n = h.geometryNormal;
    float3 tangent = normalize(cross(n, abs(n.y) < .9 ? float3(0,1,0) : float3(1,0,0)));
    float3 bitangent = cross(n, tangent);
    float3 origin = h.position + n * (.035 * range);
    float stride = .13 * range, maxDistance = .08 * range;
    for (uint test = 0; test < 4; ++test)
    {
        uint axis = (lane + test) % 4;
        float3 along = (axis < 2 ? tangent : bitangent) * ((axis & 1) ? -1.f : 1.f);
        float3 previous = origin;
        HitPayload hit;
        for (uint k = 1; k <= 3; ++k)
        {
            float3 point = origin + along * (k * stride);
            if (ProbeTraceRay(previous, along, stride, rng, hit)) break;
            if (!ProbeTraceRay(point, -n, INF, rng, hit))
            {
                nearLip = LipVote(previous, n, -along, .65 * stride, maxDistance, rng);
                previous = point;
                break;
            }
            if (!IsLipReceiver(point, n, maxDistance, hit)) break;
            previous = point;
        }
        if (!nearLip.w) continue;

        float3 firstOpen = previous;
        for (uint k = 1; k <= 8; ++k)
        {
            float3 point = firstOpen + along * (k * stride);
            if (ProbeTraceRay(previous, along, stride, rng, hit)) break;
            if (ProbeTraceRay(point, -n, INF, rng, hit))
            {
                if (IsLipReceiver(point, n, maxDistance, hit))
                    farLip = LipVote(point, n, along, .65 * stride, maxDistance, rng);
                break;
            }
            previous = point;
        }
        return;
    }
}

float4 ProbeGeometry(float3 p, uint lane, inout PCG rng, float placementRange,
                     out float4 nearLip, out float4 farLip, out float4 emissive)
{
    nearLip = farLip = emissive = 0;
    float2 tile = float2(lane & 7, lane >> 3);
    float2 moments = 0;
    float nearest = batch.halfArc;
    uint halfVotes = 0, nearestRay = 0;
    for (uint i = 0; i < 4; ++i)
    {
        float2 uv = (tile + (float2(i & 1, i >> 1) + .5) * .5) * .25 - 1;
        float3 d = unpackUnitOctahedralSnorm(uv);
        HitPayload hit;
        float dist = 1;
        if (ProbeTraceRay(p, d, INF, rng, hit))
        {
            GSInstance inst = LoadSceneInstance(hit.instance);
            HitState h = GetHitState(inst.resourceOffset, hit.primitive, hit.bary, inst, p, d, hit.hitT);
            float vote = ProbeReceiverSide(hit, inst, d, h);
            if (i == 0 && vote == 0 && hit.hitT < placementRange)
            {
                if (batch.skyLips)
                    FindSkyLips(h, placementRange, lane, rng, nearLip, farLip);
                if (batch.emissiveReceivers)
                    emissive = PlacementReceiver(LoadMaterial(inst.materialIndex), h, placementRange, rng);
            }
            halfVotes += uint(2 * vote);
            if (hit.hitT < abs(nearest))
            {
                nearest = vote == 1 ? -hit.hitT : hit.hitT;
                nearestRay = i;
            }
            dist = saturate(hit.hitT / batch.halfArc);
        }
        moments += float2(dist, dist*dist) * .25;
    }
    // Classify needs the actual ray for the signed distance. The vote count
    // and its two-bit ray index fit exactly in the existing scratch float.
    return float4(moments, nearest, float((halfVotes << 2) | nearestRay));
}

groupshared uint cellMasks[64];
groupshared uint octantMasks[8];

bool ProbeSegmentClear(float3 from, float3 to, inout PCG rng)
{
    RayDesc ray;
    if (!ProbeVisibilitySegment(from, to, ray)) return true;
    HitPayload hit;
    return !ProbeTraceRay(ray.Origin, ray.Direction, ray.TMax, rng, hit, true, ray.TMin);
}

float3 CellVector(uint slot)
{
    ProbeTask t = tasks[slot];
    return asfloat(uint3(t.first, t.count, t.origins));
}

// From each missed corner, trace along each edge at two insets and once
// along the body diagonal. The paired rays can both hit a sliver of wall
// between a sloped roof and the face. Only this search uses lattice sites.
float4 TraceProbeSurface(uint base, uint lane)
{
    uint start = lane >> 3, ray = lane & 7;
    uint missed = tasks[base + 1].placementScale;
    if (ray == 7 || !(missed & (1u << start))) return 0;
    float3 dx = CellVector(base + 1), dy = CellVector(base + 2), dz = CellVector(base + 3);
    float3 corner = float3(uint3(start, start >> 1, start >> 2) & 1);
    float inset = (ray & 1) ? .03 : .01;
    float3 a = lerp(inset, 1-inset, corner);
    float3 b = 1-a;
    if (ray < 6) b = select(uint3(0,1,2) == (ray >> 1), b, a);
    float3 from = CellVector(base) + a.x * dx + a.y * dy + a.z * dz;
    float3 delta = (b.x-a.x) * dx + (b.y-a.y) * dy + (b.z-a.z) * dz;
    float len = length(delta);
    float3 dir = delta / len;
    PCG rng = PCG(uint2(tasks[base + start].id, batch.seed), lane);
    HitPayload hit;
    if (!ProbeTraceRay(from, dir, len, rng, hit)) return 0;
    GSInstance inst = LoadSceneInstance(hit.instance);
    HitState h = GetHitState(inst.resourceOffset, hit.primitive, hit.bary, inst, from, dir, hit.hitT);
    if (ProbeReceiverSide(hit, inst, dir, h) != 0 || !all(isfinite(h.geometryNormal)) ||
        !any(h.geometryNormal != 0)) return 0;

    float3 n = h.geometryNormal;
    float3 offset = n * asfloat(tasks[base + 2].placementScale);
    float3 site = lerp(a, b, hit.hitT / len);
    float3 f = site + float3(dot(offset, CellVector(base + 4)),
        dot(offset, CellVector(base + 5)), dot(offset, CellVector(base + 6)));
    if (any(f < 0) || any(f > 1)) return 0;
    uint3 near = select(min(f, 1-f) < .25, uint3(1,4,16) << uint3(f > .5), uint3(0));
    uint sides = (near.x | near.y | near.z) & tasks[base + 3].placementScale;
    if (!sides) return 0;

    // Check the opposite corners too. A receiver with support away from
    // this face should keep the normal eight-corner reconstruction.
    uint mask = 0;
    for (uint bits = tasks[base].placementScale; bits; bits &= bits - 1)
    {
        uint c = firstbitlow(bits);
        if (ProbeSegmentClear(h.position + offset, tasks[base + c].position, rng))
            mask |= 1u << c;
    }
    static const uint faceMasks[6] = {0x55, 0xaa, 0x33, 0xcc, 0x0f, 0xf0};
    for (uint bits = sides; bits; bits &= bits - 1)
    {
        uint side = firstbitlow(bits);
        if (mask & ~faceMasks[side]) sides &= ~(1u << side);
    }
    // Retain negative evidence so a conflicting sample vetoes the plane.
    if (mask & ~missed) sides = 0;
    float3 normal = normalize(float3(dot(n, dx), dot(n, dy), dot(n, dz)));
    return float4(packUnitOctahedralSnorm(normal), dot(normal, site - .5), float(0x4000u | (sides << 8) | mask));
}

// Six tasks per disputed quadrant: face center, half-span and four shared
// corners. Use the same contributors and alpha handling as the octant bake.
void TraceFace(uint index)
{
    if (index >= batch.batchSize) return;
    uint base = batch.taskBase + index * 6;
    ProbeTask center = tasks[base];
    ProbeTask span = tasks[base + 1];
    PCG rng = PCG(uint2(span.id, batch.seed), center.first);
    uint result = 16; // Geometry between the octant centers vetoes sharing.
    if (ProbeSegmentClear(center.position - span.position, center.position + span.position, rng))
    {
        result = 0;
        for (uint bits = center.id; bits; bits &= bits - 1)
        {
            uint k = firstbitlow(bits);
            if (ProbeSegmentClear(center.position, tasks[base + 2 + k].position, rng))
                result |= 1u << k;
        }
    }
    probeSums[batch.resultBase + index] = float4(float(result), 0, 0, 0);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    if (batch.mode == ProbeSurfacesMode)
    {
        probeSums[batch.resultBase + group.x * 64 + lane] = TraceProbeSurface(batch.taskBase + group.x * 8, lane);
        return;
    }
    if (batch.mode == ProbeFacesMode)
    {
        TraceFace(group.x * 64 + lane);
        return;
    }
    if (batch.mode == ProbeCellsMode)
    {
        uint corner = lane & 7;
        ProbeTask target = tasks[batch.taskBase + group.x * 8 + corner];
        ProbeTask center = tasks[batch.taskBase + group.x * 8 + (lane >> 3)];
        float3 origin = asfloat(uint3(center.first, center.count, center.origins));
        bool visible = target.placementScale != 0;
        if (visible)
        {
            PCG rng = PCG(uint2(target.id, center.id), lane);
            visible = ProbeSegmentClear(origin, target.position, rng);
        }
        cellMasks[lane] = visible ? 1u << corner : 0;
        GroupMemoryBarrierWithGroupSync();
        if (lane < 8)
        {
            uint mask = 0;
            [unroll] for (uint i = 0; i < 8; ++i) mask |= cellMasks[lane * 8 + i];
            octantMasks[lane] = mask;
        }
        GroupMemoryBarrierWithGroupSync();
        if (!lane)
        {
            uint common = 255, combined = 0;
            uint3 packed = 0;
            [unroll] for (uint j = 0; j < 8; ++j)
            {
                uint mask = octantMasks[j];
                common &= mask;
                combined |= mask;
                packed[j / 3] |= mask << (8 * (j % 3));
            }
            probeSums[batch.resultBase + group.x] = float4(combined ? countbits(combined ^ common) : 9, float3(packed));
        }
        return;
    }
    ProbeTask task = tasks[batch.taskBase + group.x];
    PCG rng = PCG(uint2(task.id, batch.seed), batch.firstSample + lane);
    float range = batch.mode == ProbePlacementMode ? batch.halfArc / float(task.placementScale) : 0;
    uint base = batch.resultBase + group.x * batch.stride + lane;
    float4 nearLip, farLip, emissive;
    probeSums[base] = ProbeGeometry(task.position, lane, rng, range, nearLip, farLip, emissive);
    if (batch.mode == ProbePlacementMode)
    {
        if (batch.skyLips)
        {
            probeSums[base + batch.skyLips] = nearLip;
            probeSums[base + batch.skyLips + 64] = farLip;
        }
        if (batch.emissiveReceivers)
            probeSums[base + batch.emissiveReceivers] = emissive;
    }
}

#elif defined(PROBE_STAGE_RECEIVER)

#ifndef PROBE_RECEIVER
#define PROBE_RECEIVER 1
#endif
#include "IProbeGuide.h"
#include "IProbeReceivers.h"

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    ProbeTask task = tasks[batch.taskBase + group.x];
    uint stride = 10 * ColumnCount() + 3;
    uint guideStride = ReceiverHitOffset + 1;
    ReceiverPower(task, lane, group.x * (stride + guideStride) + stride);
}

#elif defined(PROBE_STAGE_REFLECTION)

#include "IBakeSurfaceCache.h"
groupshared float3 responses[64];

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    ProbeTask task = tasks[batch.taskBase + group.x];
    uint id = task.id;
    PCG sampleRng = PCG(uint2(id, batch.seed), batch.firstSample + lane);
    float3 radiance = 0;
    if (lane < batch.batchSize)
    {
        uint size = task.first;
        uint facePixels = size * size;
        uint face = id / facePixels;
        uint rem = id % facePixels;
        float2 uv = (float2(rem % size, rem / size) + sampleRng.sample2D()) / float(size);
        float4 escape;
        float3 throughput, solar, modulation;
        uint entry;
        radiance = TraceDiffusePath(task.position, CubeFaceDirection(face, uv), sampleRng, 0, 0,
                                    escape, throughput, solar, entry, modulation);
    }
    responses[lane] = radiance;
    GroupMemoryBarrierWithGroupSync();
    if (lane == 0)
    {
        float3 sum = 0;
        for (uint k = 0; k < batch.batchSize; ++k) sum += responses[k];
        float4 value = float4(sum, float(batch.batchSize)) / float(batch.totalSamples);
        if (batch.firstSample) value += probeAccum[group.x];
        if (batch.firstSample + batch.batchSize == batch.totalSamples)
            probeSums[group.x] = value;
        else
            probeAccum[group.x] = value;
    }
}

#elif defined(PROBE_STAGE_CACHE)

#include "IBakeSurfaceCache.h"

float RelativeError(uint addr, float energy)
{
    float n = float(surfaceCache[addr+1]);
    float moment = asfloat(surfaceCache[MomentIndex(addr)]);
    if (batch.perProbe)
        moment += asfloat(surfaceCache[MomentIndex(addr)+1]) + asfloat(surfaceCache[MomentIndex(addr)+2]);
    if (n < 2 || energy <= 0 || !isfinite(moment) || !isfinite(energy)) return -1;
    return sqrt(max(0, n * moment / energy - 1) / (n - 1));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    if (batch.mode == ProbeSnapshotMode || batch.mode == ProbeMeasureMode)
    {
        uint id = group.x * 64 + lane;
        uint addr = id * CacheStride();
        float energy = 0;
        for (uint j = 0; j < ColumnCount() * 3; ++j)
        {
            float sum = asfloat(surfaceCache[addr + 2 + j]);
            energy += sum * sum;
        }
        uint n = surfaceCache[addr+1];
        if (batch.mode == ProbeMeasureMode)
        {
            probeSums[id] = float4(asfloat(n), RelativeError(addr, energy), sqrt(energy) / max(n, 1u), 0);
            if (batch.perProbe && n && batch.firstSample == batch.totalSamples)
            {
                uint base = batch.cacheSlots + id * (ColumnCount()+1);
                float3 squared = 0;
                for (uint c = 0; c < ColumnCount(); ++c)
                {
                    uint a = addr + 2 + c * 3;
                    float3 mean = asfloat(uint3(surfaceCache[a], surfaceCache[a+1], surfaceCache[a+2])) / float(n);
                    squared += mean * mean;
                    probeSums[base+1+c] = float4(mean, 0);
                }
                uint m = MomentIndex(addr);
                float3 second = asfloat(uint3(surfaceCache[m], surfaceCache[m+1], surfaceCache[m+2])) / float(n);
                probeSums[base] = float4(max(0, second - squared) / max(1u, n-1), 0);
            }
        }
        else
            probeSums[id] = float4(asfloat(surfaceCache[addr]), asfloat(n),
                                   RelativeError(addr, energy), asfloat(surfaceCache[MomentIndex(addr)+1+2*batch.perProbe]));
        return;
    }

    ProbeTask task = tasks[batch.taskBase + group.x];
    uint id = task.id;
    bool refining = batch.mode == ProbeRefineMode;
    bool survey = batch.mode == ProbeSurveyMode;
    uint index = survey ? lane : (refining ? task.first : batch.firstSample) + lane;
    uint seed = refining ? batch.seed ^ 0x39ac731bu : (survey ? batch.seed : batch.seed ^ 0x5c31b697u);
    PCG rng = PCG(uint2(id, seed), index);
    if (survey || lane < (refining ? task.count : batch.batchSize))
    {
        uint start = index & ~63u;
        uint count = (refining || survey) ? 64u : min(64u, batch.totalSamples - start);
        PCG rotation = PCG(uint2(id, seed), start, 123);
        float u = (index - start + rng.sample()) / count;
        float vPhi = frac(reversebits(index - start) * (1.0f / 4294967296.0f) + rotation.sample());
        float axisZ = 2 * rotation.sample() - 1;
        float axisPhi = 2 * Pi * rotation.sample();
        float z = 1 - 2 * u;
        float phi = 2 * Pi * vPhi;
        float3 axis = float3(sqrt(saturate(1-axisZ*axisZ))*float2(cos(axisPhi),sin(axisPhi)), axisZ);
        float3 d = quatRotateToZ(axis).conjugate().rotate(float3(sqrt(saturate(1-z*z))*float2(cos(phi),sin(phi)),z));
        uint slot = min(4u, uint(5 * rotation.sample() + (index-start)) % 5u);
        float3 sunDir = ProbeSunDirection(slot);
        float4 escape;
        float3 throughput, solar;
        uint entry;
        float3 modulation;
        float3 origin = task.position, initialNormal = 0;
        if (refining)
        {
            LoadSurfaceOrigin(id * CacheStride(), index % task.origins, origin, initialNormal);
            d = quatRotateToZ(initialNormal).conjugate().rotate(SampleCosineHemisphere(rng.sample2D()));
        }
        float3 fixedLight = TraceDiffusePath(origin, d, rng, sunDir, initialNormal, escape, throughput, solar, entry, modulation);
        if (survey)
        {
            probeSums[batch.resultBase + group.x * 64 + lane] = float4(modulation, asfloat(entry == ~0u ? ~0u : entry / CacheStride()));
            return;
        }
        float sky[9] = {};
        if (escape.w == 2) SHEvalBasis9(escape.xyz, sky);
        if (refining)
        {
            entry = id * CacheStride();
            if (!lane) InterlockedAdd(surfaceCache[entry+1], task.count);
        }
        if (entry != ~0u)
        {
            float3 moment = 0;
            for (uint col = 0; col < ColumnCount(); ++col)
            {
                float3 v = 0;
                if (col == 0) v = fixedLight;
                else if (col <= 4) v = throughput * sky[col-1];
                else if (col == 5 + slot) v = solar * 5;
                uint a = entry + 2 + col * 3;
                float3 contribution = refining ? WaveActiveSum(v) : v;
                if (!refining || WaveIsFirstLane())
                    [unroll] for (uint c = 0; c < 3; ++c) AccumulateValue(a+c, contribution[c]);
                if (StatsCount()) moment += v*v;
            }
            if (StatsCount())
            {
                if (refining) moment = WaveActiveSum(moment);
                if (!refining || WaveIsFirstLane())
                {
                    if (batch.perProbe)
                    {
                        [unroll] for (uint c = 0; c < 3; ++c) AccumulateValue(MomentIndex(entry)+c, moment[c]);
                    }
                    else AccumulateValue(MomentIndex(entry), moment.x + moment.y + moment.z);
                }
            }
        }
    }
}

#else // PROBE_STAGE_GATHER

#include "IBakeSurfaceCache.h"

float RelativeError(uint addr, float energy)
{
    float n = float(surfaceCache[addr+1]);
    float moment = asfloat(surfaceCache[MomentIndex(addr)]);
    if (batch.perProbe)
        moment += asfloat(surfaceCache[MomentIndex(addr)+1]) + asfloat(surfaceCache[MomentIndex(addr)+2]);
    if (n < 2 || energy <= 0 || !isfinite(moment) || !isfinite(energy)) return -1;
    return sqrt(max(0, n * moment / energy - 1) / (n - 1));
}

groupshared float3 responses[10][64];
groupshared float skyVis[64];
groupshared float projection[9][64];
groupshared uint reused[64];
groupshared float uncertainty[64];
groupshared float4 dcSH[10];
groupshared uint retired;

#ifdef PROBE_GUIDE
#include "IProbeGuide.h"
#endif

// For stopping based on standard error, see O'Donnell, Precomputed Global Illumination in Frostbite (GDC 2018).
// https://media.contentapi.ea.com/content/dam/eacom/frostbite/files/gdc2018-precomputedgiobalilluminationinfrostbite.pdf
// Welford over complete, independently stratified 64-path blocks. The
// all-column norm includes visibility, even for transport baked under a black sky.
float4 GatherStatistics(uint base, uint columns, uint samples)
{
    uint blocks = samples / 64;
    float4 mean = batch.firstSample ? probeAccum[base] : 0;
    float4 m2 = batch.firstSample ? probeAccum[base+1] : 0;
    bool whole = samples % 64 == 0;
    if (whole)
    {
        float3 dc = dcSH[0].xyz * (4 * Pi * .28209479f / 64);
        float3 observation = dc - mean.xyz * float(blocks - 1);
        float3 delta = observation - mean.xyz;
        mean.xyz += delta / float(blocks);
        m2.xyz += delta * (observation - mean.xyz);
        if (batch.debug || batch.targetRSE > 0)
        {
            m2.w = 0;
            for (uint c = 0; c < columns; ++c)
            {
                uint addr = base + 2 + c;
                float4 avg = blocks == 1 ? 0 : probeAccum[addr];
                float4 diff = dcSH[c] - avg * float(blocks);
                avg += diff / float(blocks);
                probeAccum[addr] = avg;
                mean.w += dot(diff, diff) * (blocks - 1) / blocks;
                m2.w += dot(avg, avg);
            }
        }
    }
    probeAccum[base] = mean;
    probeAccum[base+1] = m2;
    float rse = -1;
    float divisor = float(blocks * (blocks - 1));
    if (blocks > 1 && m2.w > 0)
    {
        float error = sqrt(mean.w / (m2.w * divisor));
        if (isfinite(error)) rse = error;
    }
    float3 tolerance = .025f * abs(mean.xyz) + .001f;
    bool converged = batch.legacyStop && all(m2.xyz <= tolerance * tolerance * divisor);
    bool target = batch.targetRSE > 0 && samples >= batch.minSamples && rse >= 0 && rse <= batch.targetRSE;
    return float4(rse, 0, whole && blocks >= 16 && (converged || target) ? 1 : 0, 0);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    uint taskIndex = group.x;
    if (batch.queueStride && batch.firstSample)
        taskIndex = gatherQueue[batch.queueBase + (batch.roundIndex & 1) * batch.queueStride + group.x];
    ProbeTask task = tasks[batch.taskBase + taskIndex];
    uint id = task.id;
    uint index = batch.firstSample + lane;
    PCG rng = PCG(uint2(id, batch.seed), index);

    uint columns = ColumnCount();
    uint stride = 10 * columns + 3;
#ifdef PROBE_GUIDE
    bool gathering = batch.mode != ProbePilotMode;
    uint guideStride = batch.emissiveReceivers ? ReceiverHitOffset + 1 : ProbeGuideVectors;
    uint guideOffset = taskIndex * (stride + guideStride) + stride;
    stride += guideStride;
    if (gathering && batch.firstSample >= 64) LoadProbeGuide(guideOffset, lane);
#endif
#if defined(PROBE_GUIDE_TRAIN) && defined(PROBE_RELIGHT)
    float2 guideDir = 0;
#endif
    if (lane < batch.batchSize)
    {
        uint start = index & ~63u;
        uint count = min(64u, batch.totalSamples - start);
        PCG rotation = PCG(uint2(id, batch.seed), start, 123);
        float u = (index - start + rng.sample()) / count;
        float vPhi = frac(reversebits(index - start) * (1.0f / 4294967296.0f) + rotation.sample());
        float axisZ = 2 * rotation.sample() - 1;
        float axisPhi = 2 * Pi * rotation.sample();
#ifdef PROBE_GUIDE
        uint bin = 0;
        float invDensity = 1;
        if (gathering)
        {
            if (start)
            {
                PCG frame = PCG(uint2(id, batch.seed), 0, 123);
                frame.sample();
                axisZ = 2 * frame.sample() - 1;
                axisPhi = 2 * Pi * frame.sample();
                u = min(u, .99999994f);
                invDensity = rcp(SampleGuide(u, vPhi, bin));
            }
            else bin = (index & ~7u) + uint(vPhi * 8);
        }
#ifdef PROBE_GUIDE_TRAIN
        probeBin[lane] = bin;
        probeMoment[lane] = invDensity;
#endif
#endif
        float z = 1 - 2 * u;
        float phi = 2 * Pi * vPhi;
        float3 axis = float3(sqrt(saturate(1-axisZ*axisZ))*float2(cos(axisPhi),sin(axisPhi)), axisZ);
        float3 d = quatRotateToZ(axis).conjugate().rotate(float3(sqrt(saturate(1-z*z))*float2(cos(phi),sin(phi)),z));
        float basis[9];
        SHEvalBasis9(d, basis);
#ifdef PROBE_GUIDE
        [unroll] for (uint k = 0; k < 9; ++k) basis[k] *= invDensity;
#if defined(PROBE_GUIDE_TRAIN) && defined(PROBE_RELIGHT)
        guideDir = d.xy;
#endif
#endif
        [unroll] for (uint k = 0; k < 9; ++k) projection[k][lane] = basis[k];

        uint slot = min(4u, uint(5 * rotation.sample() + (index-start)) % 5u);
        float3 sunDir = ProbeSunDirection(slot);
        float4 escape;
        float3 throughput, solar;
        uint entry;
        float3 modulation;
        float3 fixedLight = TraceDiffusePath(task.position, d, rng, sunDir, 0, escape, throughput, solar, entry, modulation);
        float sky[9] = {};
        if (escape.w == 2) SHEvalBasis9(escape.xyz, sky);
        float energy = 0;
        for (uint col = 0; col < columns; ++col)
        {
            float3 v = 0;
            if (col == 0) v = fixedLight;
            else if (col <= 4) v = throughput * sky[col-1];
            else if (col == 5 + slot) v = solar * 5;
            if (entry != ~0u)
            {
                uint a = entry + 2 + col * 3;
                float3 sum = asfloat(uint3(surfaceCache[a], surfaceCache[a+1], surfaceCache[a+2]));
                v += modulation * sum;
                if (batch.debug) energy += dot(sum,sum);
            }
            responses[col][lane] = v;
        }
        skyVis[lane] = escape.w == 1 ? 1 : 0;
        uncertainty[lane] = -1;
        if (StatsCount() && entry != ~0u)
        {
            uncertainty[lane] = RelativeError(entry, energy);
            if (batch.debug == 2) InterlockedAdd(surfaceCache[MomentIndex(entry)+1+2*batch.perProbe], 1u);
        }
        reused[lane] = entry != ~0u ? 1 : 0;
    }
    GroupMemoryBarrierWithGroupSync();
#ifdef PROBE_GUIDE_TRAIN
#ifdef PROBE_RELIGHT
    if (gathering) UpdateProbeGuide(guideOffset, lane, guideDir);
#else
    if (gathering) UpdateProbeGuide(guideOffset, lane, 0);
#endif
#endif
    uint base = taskIndex * stride;
    uint stats = base + 9 * columns;
    uint outputBase = batch.resultBase + taskIndex * batch.stride;
    float4 sum0 = 0, sum1 = 0;
    for (uint k = lane; k < 9 * columns; k += 64)
    {
        float4 sum = 0;
        for (uint i = 0; i < batch.batchSize; ++i)
            sum += float4(responses[k/9][i], k < 9 ? skyVis[i] : 0) * projection[k%9][i];
        if (batch.mode == ProbePilotMode)
            probeSums[outputBase + k] = sum;
        else
        {
            if (batch.firstSample) sum += probeAccum[base+k];
            probeAccum[base+k] = sum;
            if (k % 9 == 0) dcSH[k / 9] = sum;
            if (k < 64) sum0 = sum;
            else sum1 = sum;
        }
    }
    if (batch.mode == ProbePilotMode) return;
    GroupMemoryBarrierWithGroupSync();
    if (lane == 0)
    {
        uint samples = batch.firstSample + batch.batchSize;
        float4 metrics = batch.firstSample ? probeAccum[stats] : 0;
        if (batch.mode == ProbeGatherMode)
        {
            float3 block = 0;
            for (uint i = 0; i < batch.batchSize; ++i)
            {
                block.x += reused[i];
                if (uncertainty[i] >= 0)
                {
                    block.y += uncertainty[i];
                    block.z += 1;
                }
            }
            metrics.xyz += block;
        }
        metrics.w = samples;
        float4 result = GatherStatistics(stats+1, columns, samples);
        retired = samples == batch.totalSamples || result.z > 0;
        if (retired)
        {
#ifdef PROBE_GUIDE
            if (batch.emissiveReceivers)
                result.y = probeAccum[guideOffset + ReceiverHitOffset].x;
#endif
            probeSums[outputBase + 9 * columns] = metrics;
            probeSums[outputBase + 9 * columns + 1] = result;
        }
        else
        {
            probeAccum[stats] = metrics;
            if (batch.queueStride)
            {
                uint slot;
                InterlockedAdd(gatherQueue[3 * batch.roundIndex], 1u, slot);
                gatherQueue[batch.queueBase + ((batch.roundIndex + 1) & 1) * batch.queueStride + slot] = taskIndex;
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (retired)
    {
        if (lane < 9 * columns) probeSums[outputBase + lane] = sum0;
        if (lane + 64 < 9 * columns) probeSums[outputBase + lane + 64] = sum1;
    }
}

#endif
