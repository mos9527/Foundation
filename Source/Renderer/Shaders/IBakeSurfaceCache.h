/**
 * @file
 * @brief Offline diffuse path reuse for probe and lightmap gathers.
 * The baker trains a spatial hash before gathering. The termination studies below explore
 * other ways to decide when to reuse an estimate.
 *
 * @note References:
 *  - Ward et al., A Ray Tracing Solution for Diffuse Interreflection (1988)
 *    - https://doi.org/10.1145/54852.378490
 *  - Ben-Artzi et al., Interactive BRDF Editing, on reuse during precomputation
 *    - https://www.cs.columbia.edu/cg/pdfs/brdfedit.pdf
 *  - Massively Parallel Path Space Filtering, on spatial hashing
 *    - https://arxiv.org/html/1902.05942v2
 *  - Unreal Engine GPU Lightmass, irradiance caching and first-bounce guiding
 *    - https://dev.epicgames.com/documentation/unreal-engine/gpu-lightmass-global-illumination-in-unreal-engine
 *  - Optimizing Path Termination for Radiance Caching Through Explicit Variance Trading
 *    - https://publikationen.bibliothek.kit.edu/1000174408
 *  - Real-time Neural Radiance Caching for Path Tracing
 *    - https://arxiv.org/abs/2106.12372
 */

// Shared by diffuse probe, reflection and lightmap tracing. Modes match the CPU batches.
#include "ProbeSurface.h"
static const uint ProbeTrainMode = 2;
static const uint ProbeGatherMode = 3;
static const uint ProbeRefineMode = 6;
static const uint ProbeSurveyMode = 7;

// Offline spatial hash. A cell represents incident diffuse lighting after
// the first surface's local light sample, before its albedo. All receivers train
// the same table, then a separate gather reads it without concurrent writes.
RWStructuredBuffer<uint> surfaceCache;
uint CacheStride() { return 2 + 3 * ColumnCount() + StatsCount() + 4 * batch.origins; }
uint MomentIndex(uint addr) { return addr + 2 + 3 * ColumnCount(); }

uint OriginIndex(uint addr, uint index) { return MomentIndex(addr) + StatsCount() + 4 * index; }

uint FindSurface(float3 p, float3 n, uint instance)
{
    uint2 key = ProbeSurfaceKey(p, n, instance, batch.invCellSize);
    uint bucket = key.x, tag = key.y;
    for (uint i = 0; i < 8; ++i)
    {
        uint addr = ((bucket + i) & (batch.cacheSlots - 1)) * CacheStride();
        uint old;
#ifdef PROBE_GATHER_ONLY
        old = surfaceCache[addr];
        if (!old) break;
        if (old == tag)
            return surfaceCache[addr+1] >= (batch.sun ? 160u : 32u) ? addr : ~0u;
#else
        if (batch.mode == ProbeTrainMode)
        {
            InterlockedCompareExchange(surfaceCache[addr], 0u, tag, old);
            if (!old || old == tag) return addr;
        }
        else
        {
            old = surfaceCache[addr];
            if (!old) break;
            if (old == tag)
            {
                // Five sun directions divide the training budget.
                // The pilot must also discover cells too sparse for final gathering.
                if (batch.mode == ProbeSurveyMode || surfaceCache[addr+1] >= (batch.sun ? 160u : 32u)) return addr;
                break;
            }
        }
#endif
    }
    return ~0u;
}

void AccumulateValue(uint addr, float value)
{
    // The L1 sky basis is signed. Use FP32 CAS so HDR values do not require
    // a scene-specific fixed-point scale or native float atomics.
    if (value == 0) return;
    uint expected = 0;
    for (;;)
    {
        uint old;
        InterlockedCompareExchange(surfaceCache[addr], expected, asuint(asfloat(expected) + value), old);
        if (old == expected) break;
        expected = old;
    }
}

void LoadSurfaceOrigin(uint addr, uint index, out float3 p, out float3 n)
{
    uint a = OriginIndex(addr, index);
    p = asfloat(uint3(surfaceCache[a], surfaceCache[a+1], surfaceCache[a+2]));
    uint oct = surfaceCache[a+3];
    n = unpackUnitOctahedralSnorm(float2(oct & 65535u, oct >> 16) * (2.0 / 65535.0) - 1);
}

// Probe rays have no competing first-segment light sample. A lightmap receiver
// supplies its hemisphere PDF for emissive MIS and can omit unscattered light.
float3 TraceDiffusePath(float3 origin, float3 d, inout PCG rng, float3 sunDir, float3 initialNormal,
    out float4 escape, out float3 throughput, out float3 solar, out uint entry, out float3 modulation,
    float receiverPDF = 0, bool indirectOnly = false)
{
    entry = ~0u;
    modulation = 0;
    escape = 0;
    throughput = solar = 0;
    float3 beta = 1, L = 0;
    // Refinement resumes just after the first diffuse scatter. Keep its
    // cosine PDF for emitter MIS and the original remaining bounce budget.
#ifdef PROBE_GATHER_ONLY
    const bool refining = false;
    const bool surveyMode = false;
#else
    bool refining = batch.mode == ProbeRefineMode;
    bool surveyMode = batch.mode == ProbeSurveyMode;
#endif
    float prevPdf = refining ? saturate(dot(initialNormal, d)) / Pi : receiverPDF;
    float3 prevNormal = initialNormal;
    for (uint bounce = refining ? 1u : 0u; bounce <= batch.bounces; ++bounce)
    {
        HitPayload hit;
        if (!ProbeTraceRay(origin, d, INF, rng, hit))
        {
            if (BakePRT())
            {
                escape = float4(d, bounce ? 2.0 : 1.0);
                throughput = beta;
            }
            else if (bounce || !indirectOnly) L += beta * ProbeSky(d);
            break;
        }
        GSInstance inst = LoadSceneInstance(hit.instance);
        HitState h = GetHitState(inst.resourceOffset, hit.primitive, hit.bary, inst, origin, d, hit.hitT);
        GSMaterial m = LoadMaterial(inst.materialIndex);
        float3 n = dot(h.geometryNormal, d) > 0 ? -h.geometryNormal : h.geometryNormal;
#ifdef PROBE_GATHER_ONLY
        const bool training = false;
#else
        bool training = batch.mode == ProbeTrainMode && bounce == 0;
#endif
        if ((bounce || !indirectOnly) && !surveyMode && !training && any(m.emissiveFactor > 0))
            L += beta * EvaluateClusterEmission(hit.instance, h.uv, float3(0, 0, -dot(h.geometryNormal, d)))
                * EmissionWeight(inst, hit, LightSampleContext(origin, prevNormal), d, prevPdf);
        if (bounce == batch.bounces) break;
        beta *= ProbeDiffuseAlbedo(m, h.uv);
        if (!any(beta > 0)) break;
        if (surveyMode)
        {
            entry = FindSurface(h.position, n, hit.instance);
            modulation = beta;
            break;
        }
        origin = OffsetRay(h.position, n);
        if (!training) L += beta * ProbeDirect(origin, n, rng);
        if (!training && batch.sun)
        {
            HitPayload blocker;
            float cosine = saturate(dot(n, sunDir));
            if (cosine > 0 && (!BakeCastsShadow(batch.sun) || !ProbeTraceRay(origin, sunDir, INF, rng, blocker)))
                solar += beta * (cosine / Pi);
        }
        // Apers et al. (Ray Tracing Gems, ch. 23, sec. 3.3.3) propose ending a path at a cached
        // indirect estimate. Here the first hit keeps its direct sample and reuses the diffuse tail.
        // https://media.contentapi.ea.com/content/dam/eacom/frostbite/files/2019-ray-tracing-gems-chapter-23-apers-edblom-derousiers-hillaire.pdf#page=20
#ifndef PROBE_NO_CACHE
#ifdef PROBE_CACHE_ONLY
        if (training)
#else
        if (bounce == 0 && (training || batch.mode == ProbeGatherMode))
#endif
        {
            // Require a cell diagonal of clearance along both surface normals.
            // This rejects back faces, thin gaps and grazing contacts on lightmaps.
            float clearance = hit.hitT * min(dot(initialNormal, d), -dot(h.geometryNormal, d));
            bool eligible = receiverPDF == 0 || clearance * batch.invCellSize > sqrt(3.f);
            if (eligible) entry = FindSurface(h.position, n, hit.instance);
#ifndef PROBE_GATHER_ONLY
            if (training)
            {
                if (entry == ~0u) break;
                // Each of the first hits owns a distinct record. Only later
                // dispatches read these offset origins and geometric normals.
                uint sampleIndex;
                InterlockedAdd(surfaceCache[entry+1], 1u, sampleIndex);
                if (sampleIndex < batch.origins)
                {
                    uint a = OriginIndex(entry, sampleIndex);
                    [unroll] for (uint c = 0; c < 3; ++c) surfaceCache[a+c] = asuint(origin[c]);
                    uint2 oct = uint2(round(saturate(packUnitOctahedralSnorm(n) * .5 + .5) * 65535));
                    surfaceCache[a+3] = oct.x | (oct.y << 16);
                }
                beta = 1; // Demodulate the first surface only.
            }
#endif
#ifndef PROBE_CACHE_ONLY
            if (!training && entry != ~0u)
            {
                modulation = beta / float(surfaceCache[entry+1]);
                break;
            }
#endif
        }
#endif
        d = quatRotateToZ(n).conjugate().rotate(SampleCosineHemisphere(rng.sample2D()));
        prevNormal = n;
        prevPdf = saturate(dot(n, d)) / Pi;
    }
    return L;
}
