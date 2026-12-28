// Screen-space feedback inspired by NVIDIA RTXPT's NEE-AT light sampler and per-pixel reservoir.
// Raster and primary surface NEE share a mixture of the spatial proposal and the previous tile's
// weighted light IDs. We resample the emitter and test visibility for the selected candidate.
// https://github.com/NVIDIA-RTX/RTXPT/blob/f08d1c739071e0faad0c7c274d861124c511abab/Rtxpt/Shaders/PathTracer/Lighting/LightSampler.hlsli#L184-L198
// https://github.com/NVIDIA-RTX/RTXPT/blob/f08d1c739071e0faad0c7c274d861124c511abab/Rtxpt/Shaders/PathTracer/Lighting/LightingTypes.hlsli#L184
StructuredBuffer<uint2> previousLights;
RWStructuredBuffer<uint2> feedbackLights;
struct GuideParams
{
    uint2 extent;
    uint valid;
    uint localCount;
};
[[vk::push_constant]] GuideParams guideParams;

uint GuideTile(uint2 pixel)
{
    if (any(pixel >= guideParams.extent)) return ~0u;
    uint2 tile = (pixel + previousLights[0]) / 8u;
    return 1u + (tile.y * ((guideParams.extent.x + 14u) / 8u) + tile.x) * 8u;
}

// Sparse feedback rotates one writer per 4x2 stratum. Clear misses before any early return.
uint BeginFeedback(uint2 pixel, uint2 lightingStep = uint2(1, 1))
{
    uint slot = pixel.y * guideParams.extent.x + pixel.x;
    feedbackLights[slot] = 0;
    if (globalParams.neeATDenseFeedback != 0) return slot;
    uint phase = (0u - globalParams.frameNumber) & 3u;
    uint row = phase >> 1;
    uint col = ((phase & 1u) ^ row) | ((globalParams.frameNumber >> 1) & 2u);
    // Realtime PT only shades the top-left pixel of a reduced-rate cell.
    uint2 writer = uint2(col, row) & ~(lightingStep - 1u);
    if (any((pixel & uint2(3, 1)) != writer)) return ~0u;
    return slot;
}

void RecordFeedback(uint slot, uint id, float3 contribution, uint subSample = 0)
{
    if (slot == ~0u) return;
    float w = dot(max(contribution, 0.0f), float3(0.2126f, 0.7152f, 0.0722f));
    if (isfinite(w) && w > 0.0f)
    {
        float exponent = clamp(globalParams.neeATWeightExponent, 0.0f, 2.0f);
        w = min(w, 1e12f);
        if (exponent != 1.0f) w = exponent == 0.0f ? 1.0f : pow(w, exponent);
        // Reservoir-sample one ID across raster visibility draws or progressive PT subsamples.
        if (subSample > 0)
        {
            uint2 prior = feedbackLights[slot];
            float sum = asfloat(prior.y) + w;
            PCG rng = PCG(uint2(slot, subSample), globalParams.frameNumber, 0x513fcdu);
            if (rng.sample() * sum >= w) id = prior.x;
            w = sum;
        }
        feedbackLights[slot] = uint2(id, asuint(w));
    }
}

// Resample candidates from the same mixture before tracing visibility.
// Keep the original mixture PDF for MIS and correct only the chosen estimate.
struct NEEReservoir
{
    float total;
    float selected;

    [mutating] bool Consider(float3 estimate, float cosine, float u)
    {
        float w = dot(max(estimate, 0.0f), float3(0.2126f, 0.7152f, 0.0722f)) * max(0.05f, abs(cosine));
        if (!(w > 0) || !isfinite(w)) return false;
        total += w;
        if (u * total >= w) return false;
        selected = w;
        return true;
    }

    float Correction(uint count) { return (total / selected) / float(count); }
};

uint ReprojectGuide(float3 world)
{
    if (guideParams.valid == 0u) return ~0u;
    float4 clip = mul(globalParams.previousViewProj, float4(world, 1));
    if (clip.w <= 0 || clip.z <= 0 || clip.z > clip.w) return ~0u;
    float2 uv = clip.xy / clip.w * float2(0.5f, -0.5f) + 0.5f;
    if (!all(uv >= 0 && uv < 1)) return ~0u;
    return GuideTile(uint2(uv * float2(guideParams.extent)));
}

struct LightGuide
{
    uint2 entries[8];
    float total;
    uint count;

    float HistoryShare()
    {
        // Reserve spatial support for lights absent from the previous tile.
        return count >= clamp(globalParams.neeATMinSamples, 1u, 8u) ?
            clamp(globalParams.neeATHistoryShare, 0.0f, 0.95f) : 0.0f;
    }

    float Probability(uint id)
    {
        // Several strata can select the same light.
        float sum = 0;
        [unroll] for (uint i = 0; i < 8; ++i)
            if (entries[i].x == id) sum += asfloat(entries[i].y);
        return sum / total;
    }

    uint Pick(float u)
    {
        float target = u * total;
        float sum = 0;
        uint id = 0;
        [unroll] for (uint i = 0; i < 8; ++i)
        {
            float weight = asfloat(entries[i].y);
            if (weight > 0 && sum <= target) id = entries[i].x;
            sum += weight;
        }
        return id;
    }
};

LightGuide LoadGuide(uint tile)
{
    LightGuide guide = {};
    if (useGuide && tile != ~0u)
    {
        [unroll] for (uint i = 0; i < 8; ++i)
        {
            guide.entries[i] = previousLights[tile + i];
            float weight = asfloat(guide.entries[i].y);
            guide.total += weight;
            if (weight > 0) ++guide.count;
        }
    }
    return guide;
}

bool SampleSpatial(LightSampleContext ctx, float u, bool uniformLights, out uint id, out float pmf)
{
#ifdef LIGHT_BVH_ANALYTIC_ONLY
    if (uniformLights)
    {
        uint n = guideParams.localCount;
        if (!n) { id = ~0u; pmf = 0; return false; }
        id = GSLoad<uint>(lightBVHLightIndices, globalParams.lightBVHLightIndices.offset + min(uint(u * n), n - 1));
        pmf = 1.0f / float(n);
        return true;
    }
    return SampleFiniteLightSelection(globalParams.lightBVHAnalyticRoot, ctx, u, id, pmf);
#else
    return SampleLightSelection(ctx, u, id, pmf, uniformLights);
#endif
}

float SpatialPMF(LightSampleContext ctx, uint id, bool uniformLights)
{
#ifdef LIGHT_BVH_ANALYTIC_ONLY
    if (uniformLights) return 1.0f / float(guideParams.localCount);
    uint leaf;
    float branch = EvalFiniteTraversalPdf(globalParams.lightBVHAnalyticRoot, ctx.p(), ctx.ns,
                                          ctx.upperHemisphere, id, leaf);
    return branch > 0 ? branch * EvalLeafLightPdf(leaf, id) : 0;
#else
    return EvalLightSelectionPMF(ctx, id, uniformLights);
#endif
}

float GuidedPMF(LightSampleContext ctx, uint id, bool uniformLights)
{
    float spatial = SpatialPMF(ctx, id, uniformLights);
    LightGuide guide = LoadGuide(ctx.guideTile);
    float share = guide.HistoryShare();
    if (share <= 0) return spatial;
    return (1 - share) * spatial + share * guide.Probability(id);
}

// Split one random dimension to preserve the original sequence and ray budget.
bool SampleGuided(LightGuide guide, LightSampleContext ctx, float u, bool uniformLights, out uint id, out float pmf)
{
    float share = guide.HistoryShare();
    if (u < share)
    {
        id = guide.Pick(u / share);
#ifdef LIGHT_BVH_ANALYTIC_ONLY
        // A light can become distant or inactive without changing the table size.
        GSLight light = GetLight(id);
        uint type = GSLightType(light);
        if (type == kGSLightTypeEnvironment || type == kGSLightTypeDirectional || ComputeLightProposalWeight(light) <= 0)
        {
            pmf = 0;
            return false;
        }
#endif
        pmf = SpatialPMF(ctx, id, uniformLights);
    }
    else if (!SampleSpatial(ctx, (u - share) / (1 - share), uniformLights, id, pmf))
        return false;
    if (share > 0) pmf = (1 - share) * pmf + share * guide.Probability(id);
    return pmf > 0;
}

bool SampleGuided(LightSampleContext ctx, float u, bool uniformLights, out uint id, out float pmf)
{
    return SampleGuided(LoadGuide(ctx.guideTile), ctx, u, uniformLights, id, pmf);
}
