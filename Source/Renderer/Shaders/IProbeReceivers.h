/**
 * @file
 * @brief Estimate how strongly each probe direction affects nearby receivers.
 * These papers explore related sampling problems. For the squared interpolation weights and
 * cosine-convolved SH kernel used here, see section B3 of ../Rasterizer/PATH_GUIDED_BAKE_PLAN.md.
 *
 * @note References:
 *  - A Data-Driven Paradigm for Precomputed Radiance Transfer, on sampling lighting conditions
 *    - https://arxiv.org/abs/2206.13112
 *  - Adaptive Dynamic Global Illumination, on selecting probes and directions
 *    - https://sayan1an.github.io/adgi.html
 *  - Global Illumination Based on Surfels, slides 87-110 on directional sampling
 *    - https://advances.realtimerendering.com/s2021/SIGGRAPH%20Advances%202021%20-%20Surfel%20GI.pdf#page=87
 */

// One surface survey per probe. The guide uses only the angular response,
// never the measured surfaces' radiance. The survey RNG is independent of
// the paths that estimate transfer.
#include "ProbeLighting.h"

groupshared float4 receivers[64];
groupshared float influence[64];
StructuredBuffer<GSProbeVolume> receiverVolume;

float4 SurveyReceiver(ProbeTask task, uint lane)
{
    influence[lane] = 0;
    PCG rng = PCG(uint2(task.id, batch.seed ^ 0xcce14517u), lane);
    float z = 1 - (float(lane / 8) + rng.sample()) * .25f;
    float phi = (float(lane % 8) + rng.sample()) * (Pi * .25f);
    float3 d = float3(sqrt(saturate(1-z*z)) * float2(cos(phi), sin(phi)), z);
    HitPayload hit;
    if (!ProbeTraceRay(task.position, d, INF, rng, hit)) return 0;
    GSInstance inst = LoadSceneInstance(hit.instance);
    HitState h = GetHitState(inst.resourceOffset, hit.primitive, hit.bary, inst, task.position, d, hit.hitT);
    ProbeReceiverSide(hit, inst, d, h);
    float cosine = -dot(h.geometryNormal, d);
    if (cosine <= 0 || !all(isfinite(h.normal))) return 0;
    GSProbeVolume volume = receiverVolume[0];
    float3 x = ProbeGridPosition(volume, h.position);
    uint2 baseCell;
    if (!ProbeCovered(volume,x,baseCell)) return 0;
    ProbeBasis basis = {task.id};
    float support;
    float a = SampleVolume(volume, baseCell, x, h.position, h.normal, basis, support).lighting.x;
    // Convert solid angle to surface area. Limit grazing outliers.
    float area = hit.hitT * hit.hitT / max(cosine, .05f);
    influence[lane] = a * a;
    return float4(h.normal, area * a * a);
}

float ReceiverPower(ProbeTask task, uint lane, uint offset)
{
    receivers[lane] = SurveyReceiver(task, lane);
    GroupMemoryBarrierWithGroupSync();

    // Use the center of this bin in the same random frame as the pilot.
    PCG frame = PCG(uint2(task.id, batch.seed), 0, 123);
    frame.sample();
    float z = 2 * frame.sample() - 1;
    float phi = 2 * Pi * frame.sample();
    float3 axis = float3(sqrt(saturate(1-z*z)) * float2(cos(phi), sin(phi)), z);
    z = 1 - (float(lane / 8) + .5f) * .25f;
    phi = (float(lane % 8) + .5f) * (Pi * .25f);
    float3 d = quatRotateToZ(axis).conjugate().rotate(float3(sqrt(1-z*z) * float2(cos(phi), sin(phi)), z));

    float power = 0, total = 0, influenceSum = 0;
    uint hits = 0;
    for (uint i = 0; i < 64; ++i)
    {
        float4 r = receivers[i];
        // Addition theorem for L0..L2 with cosine factors (1, 2/3, 1/4).
        // Sum squared responses directly instead of storing a 9x9 matrix.
        float c = dot(r.xyz, d);
        float kernel = 1 + 2*c + .625f*(3*c*c - 1);
        power += r.w * kernel * kernel;
        total += r.w;
        influenceSum += influence[i];
        hits += uint(r.w > 0);
    }
    // Normalize by the isotropic second moment (1 + 4/3 + 5/16).
    // A few tiny interpolation weights give weak evidence for a preferred
    // normal. Fade toward Relit until they add up to one full-weight hit.
    float strength = .85f * saturate(influenceSum);
    float factor = total > 0 ? lerp(1.f, power / (total * (127.f / 48.f)), strength) : 1;
    guide[lane] = factor;
    GroupMemoryBarrierWithGroupSync();
    if (lane < 16)
    {
        uint i = 4 * lane;
        probeAccum[offset + ProbeGuideVectors + lane] = float4(guide[i], guide[i+1], guide[i+2], guide[i+3]);
    }
    if (!lane) probeAccum[offset + ReceiverHitOffset] = float4(hits, 0, 0, 0);
    GroupMemoryBarrierWithGroupSync();
    return factor;
}
