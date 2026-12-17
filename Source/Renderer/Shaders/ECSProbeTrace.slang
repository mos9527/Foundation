// Camera-independent Lambertian path tracer with chunk-local lighting accumulation.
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

// Measure nearby emission at a receiving surface. The cosine sample also works
// when emissive meshes are not registered for explicit light sampling.
float4 PlacementReceiver(GSMaterial material, HitState h, float range, PCG visibilityRng)
{
    PCG rng = visibilityRng;
    float3 origin = OffsetRay(h.position, h.geometryNormal);
    float3 light = 0;
    // A cosine draw can also find contributing emitters absent from the light tree.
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

// Follow the receiving side of a surface. A distant hit or a face pointing
// the other way belongs to different geometry.
bool IsLipReceiver(float3 point, float3 normal, float maxDistance, HitPayload hit)
{
    if (hit.hitT > maxDistance) return false;
    GSInstance inst = LoadSceneInstance(hit.instance);
    HitState h = GetHitState(inst.resourceOffset, hit.primitive, hit.bary, inst, point, -normal, hit.hitT);
    return dot(h.geometryNormal, normal) > .85;
}

// Vote just inside the covered surface. Keep the confirmed point when moving
// away from the opening would cross a wall or leave the receiver.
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
        // Find the first sky escape within three lateral steps of the surface hit.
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

        // An opening can have a second receiver across it. Credit each lip's
        // own brick once, even when both observations came from the same probe.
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

// Four stratified rays per octahedral texel. Use one front-facing first hit
// per texel for placement, with an independent copy of the ray RNG.
float4 ProbeGeometry(float3 p, uint lane, inout PCG rng, float placementRange,
                     out float4 nearLip, out float4 farLip, out float4 emissive)
{
    nearLip = farLip = emissive = 0;
    float2 tile = float2(lane & 7, lane >> 3);
    float2 moments = 0;
    float nearest = batch.halfArc, backfaces = 0;
    for (uint i = 0; i < 4; ++i)
    {
        float2 uv = (tile + (float2(i & 1, i >> 1) + .5) * .5) * .25 - 1;
        float3 d = unpackUnitOctahedralSnorm(uv);
        HitPayload hit;
        float dist = 1;
        // A deep solid can extend beyond the local moment range. Classify it using the full ray.
        if (ProbeTraceRay(p, d, INF, rng, hit))
        {
            GSInstance inst = LoadSceneInstance(hit.instance);
            HitState h = GetHitState(inst.resourceOffset, hit.primitive, hit.bary, inst, p, d, hit.hitT);
            bool back = dot(h.geometryNormal, d) > 0;
            if (i == 0 && !back && hit.hitT < placementRange)
            {
                if (batch.skyLips)
                    FindSkyLips(h, placementRange, lane, rng, nearLip, farLip);
                if (batch.emissiveReceivers)
                    emissive = PlacementReceiver(LoadMaterial(inst.materialIndex), h, placementRange, rng);
            }
            if (back) backfaces += .25;
            if (hit.hitT < abs(nearest)) nearest = back ? -hit.hitT : hit.hitT;
            dist = saturate(hit.hitT / batch.halfArc);
        }
        moments += float2(dist, dist*dist) * .25;
    }
    return float4(moments, nearest, backfaces);
}

groupshared float4 responses[10][64];
groupshared float projection[9][64];
groupshared uint reused[64];
groupshared float uncertainty[64];

// Each group owns a stable task index for the duration of this dispatch.
// Publish DC to lane zero without reading a UAV written by a different lane.
groupshared float4 cumulativeSH[90];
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
    // xyz track the static DC mean and variance. The two w lanes store the
    // sum of squared deviations and squared norm across all transfer columns.
    float4 mean = batch.firstSample ? probeAccum[base] : 0;
    float4 m2 = batch.firstSample ? probeAccum[base+1] : 0;
    bool whole = samples % 64 == 0;
    if (whole)
    {
        float3 dc = cumulativeSH[0].xyz * (4 * Pi * .28209479f / 64);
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
                float4 diff = cumulativeSH[c * 9] - avg * float(blocks);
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
    if (blocks > 1)
    {
        if (m2.w > 0)
        {
            float error = sqrt(mean.w / (m2.w * divisor));
            if (isfinite(error)) rse = error;
        }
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
    if (batch.mode == ProbeCellsMode)
    {
        uint corner = lane & 7;
        ProbeTask target = tasks[batch.taskBase + group.x * 8 + corner];
        ProbeTask center = tasks[batch.taskBase + group.x * 8 + (lane >> 3)];
        float3 origin = asfloat(uint3(center.first, center.count, center.origins));
        float3 ray = target.position - origin;
        float dist = length(ray);
        bool visible = target.placementScale != 0;
        // Neither endpoint is a shading hit. A full surface bias can skip a floor next to the octant center.
        const float epsilon = 1e-6f;
        if (visible && dist > 2 * epsilon)
        {
            PCG rng = PCG(uint2(target.id, center.id), lane);
            HitPayload hit;
            visible = !ProbeTraceRay(origin, ray / dist, dist - epsilon, rng, hit, true, epsilon);
        }
        reused[lane] = visible ? 1u << corner : 0;
        GroupMemoryBarrierWithGroupSync();
        if (lane < 8)
        {
            uint mask = 0;
            [unroll] for (uint i = 0; i < 8; ++i) mask |= reused[lane * 8 + i];
            projection[0][lane] = float(mask);
        }
        GroupMemoryBarrierWithGroupSync();
        if (!lane)
        {
            uint common = 255, combined = 0;
            // Preserve all eight masks in the existing float4 readback. Each float holds up to 24 exact bits.
            uint3 packed = 0;
            [unroll] for (uint j = 0; j < 8; ++j)
            {
                uint mask = uint(projection[0][j]);
                common &= mask;
                combined |= mask;
                packed[j / 3] |= mask << (8 * (j % 3));
            }
            probeSums[batch.resultBase + group.x] = float4(combined ? countbits(combined ^ common) : 9, float3(packed));
        }
        return;
    }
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
                // Trace of the covariance of the sample mean, separately for
                // each color channel so a colored first hit can modulate it.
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
    uint taskIndex = group.x;
    if (batch.queueStride && batch.firstSample)
        taskIndex = gatherQueue[batch.queueBase + (batch.roundIndex & 1) * batch.queueStride + group.x];
    ProbeTask task = tasks[batch.taskBase + taskIndex];
    uint id = task.id;
    if (batch.mode == ProbeReflectionMode) // One workgroup per panorama texel.
    {
        PCG sampleRng = PCG(uint2(id, batch.seed), batch.firstSample + lane);
        float3 radiance = 0;
        if (lane < batch.batchSize)
        {
            uint2 size = uint2(task.first, task.first / 2);
            float2 uv = (float2(id % size.x, id / size.x) + sampleRng.sample2D()) / size;
            float4 escape;
            float3 throughput, solar, modulation;
            uint entry;
            radiance = TraceDiffusePath(task.position, EnvMapUVToDir(uv, 0), sampleRng, 0, 0,
                                        escape, throughput, solar, entry, modulation);
        }
        responses[0][lane] = float4(radiance, 0);
        GroupMemoryBarrierWithGroupSync();
        if (lane == 0)
        {
            float3 sum = 0;
            for (uint k = 0; k < batch.batchSize; ++k) sum += responses[0][k].rgb;
            float4 value = float4(sum, float(batch.batchSize)) / float(batch.totalSamples);
            if (batch.firstSample) value += probeAccum[group.x];
            if (batch.firstSample + batch.batchSize == batch.totalSamples)
                probeSums[group.x] = value;
            else
                probeAccum[group.x] = value;
        }
        return;
    }
    bool refining = batch.mode == ProbeRefineMode;
    bool training = refining || batch.mode == ProbeTrainMode;
    bool survey = batch.mode == ProbeSurveyMode;
    uint index = survey ? lane : (refining ? task.first : batch.firstSample) + lane;
    uint seed = refining ? batch.seed ^ 0x39ac731bu : (training ? batch.seed ^ 0x5c31b697u : batch.seed);
    PCG rng = PCG(uint2(id, seed), index);
    if (batch.mode == ProbeGeometryMode || batch.mode == ProbePlacementMode)
    {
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
        return;
    }
    // [9 SH per column][cache metrics][mean, m2][one DC mean per column].
    uint columns = ColumnCount();
    uint stride = 10 * columns + 3;
#ifdef PROBE_GUIDE
    bool gathering = !training && !survey && batch.mode != ProbePilotMode;
    uint guideStride = ProbeGuideVectors;
    float receiverPower = 1;
#ifdef PROBE_RECEIVER
    guideStride = ReceiverHitOffset + 1;
#endif
    uint guideOffset = taskIndex * (stride + guideStride) + stride;
    stride += guideStride;
#ifdef PROBE_RECEIVER
    if (gathering && !batch.firstSample) receiverPower = ReceiverPower(task, lane, guideOffset);
#endif
    uint bin = 0;
    float invDensity = 1;
    float3 guideDirection = 0;
    if (gathering && batch.firstSample >= 64) LoadProbeGuide(guideOffset, lane);
#endif
    if (survey || lane < (refining ? task.count : batch.batchSize))
    {
        // Each 64-path block spans the whole sphere, including when a probe converges early.
        uint start = index & ~63u;
        uint count = (refining || survey) ? 64u : min(64u, batch.totalSamples - start);
        PCG rotation = PCG(uint2(id, seed), start, 123);
        float u = (index - start + rng.sample()) / count;
        float vPhi = frac(reversebits(index - start) * (1.0f / 4294967296.0f) + rotation.sample());
        // Randomize the polar axis as well to decorrelate stratification from walls.
        float axisZ = 2 * rotation.sample() - 1;
        float axisPhi = 2 * Pi * rotation.sample();
#ifdef PROBE_GUIDE
        if (gathering)
        {
            // Keep the first block's random polar axis for this probe. The
            // azimuth scramble and independent sun-slot shift change per block.
            if (start)
            {
                PCG frame = PCG(uint2(id, seed), 0, 123);
                frame.sample();
                axisZ = 2 * frame.sample() - 1;
                axisPhi = 2 * Pi * frame.sample();
                u = min(u, .99999994f);
                invDensity = rcp(SampleGuide(u, vPhi, bin));
            }
            else bin = (index & ~7u) + uint(vPhi * 8);
        }
#endif
        float z = 1 - 2 * u;
        float phi = 2 * Pi * vPhi;
        float3 axis = float3(sqrt(saturate(1-axisZ*axisZ))*float2(cos(axisPhi),sin(axisPhi)), axisZ);
        float3 d = quatRotateToZ(axis).conjugate().rotate(float3(sqrt(saturate(1-z*z))*float2(cos(phi),sin(phi)),z));
        if (!training && !survey)
        {
            float basis[9];
            SHEvalBasis9(d, basis);
#ifdef PROBE_GUIDE
            guideDirection = d;
            // Pack multiplies by 4*pi/N. Correct all signed columns and sky
            // visibility using the density relative to a uniform sphere.
            [unroll] for (uint k = 0; k < 9; ++k) basis[k] *= invDensity;
#endif
            [unroll] for (uint k = 0; k < 9; ++k) projection[k][lane] = basis[k];
        }
        uint slot = min(4u, uint(5 * rotation.sample() + (index-start)) % 5u);
        float theta = (float(slot)*.5 - 1) * batch.halfArc;
        float3 sunDir = -(cos(theta)*batch.center + sin(theta)*batch.tangent);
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
        float energy = 0;
        float3 moment = 0;
        for (uint col = 0; col < ColumnCount(); ++col)
        {
            float3 v = 0;
            if (col == 0) v = fixedLight;
            else if (col <= 4) v = throughput * sky[col-1];
            else if (col == 5 + slot) v = solar * 5;
            if (entry != ~0u)
            {
                uint a = entry + 2 + col * 3;
                if (training)
                {
                    // Every active lane in a refinement group targets the same cell.
                    // Combine before contending for the same FP32 CAS, including short tails.
                    float3 contribution = v;
                    if (refining) contribution = WaveActiveSum(v);
                    if (!refining || WaveIsFirstLane())
                        [unroll] for (uint c = 0; c < 3; ++c) AccumulateValue(a+c, contribution[c]);
                    if (StatsCount()) moment += v*v;
                }
                else
                {
                    float3 sum = asfloat(uint3(surfaceCache[a], surfaceCache[a+1], surfaceCache[a+2]));
                    v += modulation * sum;
                    if (batch.debug) energy += dot(sum,sum);
                }
            }
            responses[col][lane] = float4(v, col == 0 && escape.w == 1 ? 1 : 0);
        }
        uncertainty[lane] = -1;
        if (StatsCount() && entry != ~0u)
        {
            if (training)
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
            else
            {
                uncertainty[lane] = RelativeError(entry, energy);
                if (batch.debug == 2) InterlockedAdd(surfaceCache[MomentIndex(entry)+1+2*batch.perProbe], 1u);
            }
        }
        reused[lane] = entry != ~0u ? 1 : 0;
    }
    if (training) return;
    GroupMemoryBarrierWithGroupSync();
#ifdef PROBE_GUIDE
    if (gathering) UpdateProbeGuide(guideOffset, lane, bin, guideDirection, invDensity, receiverPower);
#endif
    // Each column holds nine RGB coefficients. Visibility uses the fourth component of column zero.
    uint base = taskIndex * stride;
    uint stats = base + 9 * columns;
    uint outputBase = batch.resultBase + taskIndex * batch.stride;
    for (uint k = lane; k < 9 * columns; k += 64)
    {
        float4 sum = 0;
        for (uint i = 0; i < batch.batchSize; ++i)
            sum += responses[k/9][i] * projection[k%9][i];
        if (batch.mode == ProbePilotMode)
            probeSums[outputBase + k] = sum;
        else
        {
            if (batch.firstSample) sum += probeAccum[base+k];
            probeAccum[base+k] = sum;
            cumulativeSH[k] = sum;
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
#ifdef PROBE_RECEIVER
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
                // Each counter doubles as the next DispatchIndirect group count.
                uint slot;
                InterlockedAdd(gatherQueue[3 * batch.roundIndex], 1u, slot);
                gatherQueue[batch.queueBase + ((batch.roundIndex + 1) & 1) * batch.queueStride + slot] = taskIndex;
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (retired)
        for (uint k = lane; k < 9 * columns; k += 64)
            probeSums[outputBase + k] = cumulativeSH[k];
}
