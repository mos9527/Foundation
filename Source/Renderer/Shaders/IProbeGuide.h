/**
 * @file
 * @brief First-direction sampling for relightable probes.
 * The minimax and group weighting papers below give context for the retired B4 experiment.
 * See ../Rasterizer/PATH_GUIDED_BAKE_PLAN.md for the comparison with the current RMS targets.
 *
 * @note References:
 *  - He and Owen, Optimal Mixture Weights in Multiple Importance Sampling, sec. 3.3
 *    - https://ar5iv.labs.arxiv.org/html/1411.3954#S3.SS3.p7
 *  - Roy and Evangelou, Selection of Proposal Distributions for Multiple Importance Sampling, sec. 3.2
 *    - https://arxiv.org/html/1805.00829v4#S3.SS2
 *  - Beh and Morio, importance sampling for several expectations, Theorems 3.2 and 5.3
 *    - https://arxiv.org/html/2611.20831v1#S3.SS2
 *    - https://arxiv.org/html/2611.20831v1#S5.SS3
 *  - Sagawa et al., Distributionally Robust Neural Networks for Group Shifts, sec. 5
 *    - https://ar5iv.labs.arxiv.org/html/1911.08731#S5
 *  - Agarwal and Zhang, Minimax Regret Optimization for Robust Machine Learning under Distribution Shift
 *    - https://proceedings.mlr.press/v178/agarwal22b.html
 */

// One immutable first-direction proposal per probe between checkpoints.
// Each task appends 16 float4 moments and 18 float4 CDF entries to probeAccum.
#include "IBakeGuide.h"
static const uint ProbeGuideVectors = 16 + 18;
#ifdef PROBE_RECEIVER
#include "IProbeReceivers.h"
#endif

groupshared uint probeBin[64];
groupshared float probeMoment[64];

void LoadProbeGuide(uint offset, uint lane)
{
    if (lane < 18)
    {
        float4 v = probeAccum[offset + 16 + lane];
        [unroll] for (uint i = 0; i < 4; ++i) guide[4 * lane + i] = v[i];
    }
    GroupMemoryBarrierWithGroupSync();
}

// All columns already include any cached continuation. The sampled solar
// term already carries the reciprocal slot probability. Keep this noise in
// the RMS target, even when the actual scene has no sky illumination.
float ProbeGuidePower(uint lane, float3 d)
{
#ifdef PROBE_RELIGHT
    // Two analytic sky gradients 1 + 0.6*y +/- 0.6*x, crossed with the
    // available sun positions. Use the authored light scales as a prior,
    // falling back to white for lights turned off at bake time.
    GSLight sky = LoadSceneLight(0);
    float3 tint = sky.color * sky.power;
    if (!any(tint > 0)) tint = 1;
    float4 fixedLight = responses[0][lane];
    // Evaluate visible sky along d. Bounced sky uses the asset's real L0/L1 basis.
    float3 mean = fixedLight.xyz + tint * (fixedLight.w * (1 + .6f * d.y)
                + responses[1][lane].xyz / .28209479f + responses[2][lane].xyz * (.6f / .48860251f));
    float3 delta = .6f * tint * (fixedLight.w * d.x + responses[4][lane].xyz / .48860251f);
    float power = dot(mean, mean);
    if (batch.sun)
    {
        GSLight sun = LoadSceneLight(batch.sun);
        float3 scale = sun.color * sun.power;
        if (!any(scale > 0)) scale = 1;
        power = 0;
        [unroll] for (uint i = 5; i < 10; ++i)
        {
            float3 v = mean + scale * responses[i][lane].xyz;
            power += .2f * dot(v, v);
        }
    }
    return power + dot(delta, delta);
#else
    float power = 0;
    for (uint c = 0; c < ColumnCount(); ++c)
    {
        float4 v = responses[c][lane];
        power += dot(v, v);
    }
    return power;
#endif
}

void UpdateProbeGuide(uint offset, uint lane, uint bin, float3 d, float invDensity, float receiverPower)
{
    uint last = batch.totalSamples > 4096 ? 4096 : batch.totalSamples > 1024 ? 1024 :
                batch.totalSamples > 256 ? 256 : 64;
    if (batch.firstSample >= last) return;

    if (lane < batch.batchSize)
    {
        // Estimate the bin integral of squared response. Apply 1/pdf once.
        float m = ProbeGuidePower(lane, d) * invDensity;
        probeBin[lane] = bin;
        probeMoment[lane] = isfinite(m) ? m : 0;
    }
    GroupMemoryBarrierWithGroupSync();
    // Fixed reduction order also handles split blocks and multiple samples
    // in a single bin. No atomics or reads from other probes.
    float sum = 0;
    for (uint i = 0; i < batch.batchSize; ++i)
        if (probeBin[i] == lane) sum += probeMoment[i];
    guide[lane] = sum;
    GroupMemoryBarrierWithGroupSync();
    uint end = batch.firstSample + batch.batchSize;
    bool rebuild = end == 64 || end == 256 || end == 1024 || end == 4096;
    // A single lane owns each packed UAV vector for both reads and writes.
    float4 moments = 0;
    if (lane < 16)
    {
        uint i = lane * 4;
        moments = float4(guide[i], guide[i+1], guide[i+2], guide[i+3]);
        if (batch.firstSample) moments += probeAccum[offset + lane];
        if (end < last) probeAccum[offset + lane] = moments;
    }
    if (rebuild)
    {
        if (lane < 16)
            [unroll] for (uint j = 0; j < 4; ++j) guide[4 * lane + j] = moments[j];
        GroupMemoryBarrierWithGroupSync();
#ifdef PROBE_RECEIVER
        if (batch.firstSample) receiverPower = probeAccum[offset + ProbeGuideVectors + lane/4][lane%4];
#endif
        BuildGuide(guide[lane] * receiverPower, lane);
        if (lane < 18)
        {
            uint i = lane * 4;
            probeAccum[offset + 16 + lane] = float4(guide[i], guide[i+1], guide[i+2], guide[i+3]);
        }
    }
}
