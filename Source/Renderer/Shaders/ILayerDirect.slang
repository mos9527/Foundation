// Shared by the forward reference, full-resolution front producer and deeper layers.
#define gLights lights
#define LIGHT_BVH_ANALYTIC_ONLY
#include "ILightBVH.slang"
#undef gLights

void LayerLight(uint id, float weight, float2 u, uint2 pixel, LightSampleContext ctx, BasicPBRBSDF bsdf,
                quat toLocal, float3 wo, inout float3 d, inout float3 s, inout uint queries, bool receiveShadows)
{
    GSLight light = RasterLightForView(GetLight(id), id == globalParams.rasterMainLight, ctx.p(), globalParams.dbgViewFlags);
    uint type = GSLightType(light);
    if ((type == kGSLightTypePoint || type == kGSLightTypeSpot) &&
        MaxComponent(light.color * light.power) < globalParams.rasterMinLightTileIncidentEnergy *
                                                  LengthSquared(light.position - ctx.p()))
        return;
    LightLiSample sample = SampleAnalyticLight(light, ctx, u);
    float3 wi = toLocal.rotate(sample.wi);
    if (sample.pdf <= 0 || wi.z <= 0) return;
#if OIT_RT
    if (receiveShadows && GSLightHasFlag(light, uint(GSLightFlagsBits.UseShadow)))
    {
        ++queries;
        weight *= RasterShadowVisibility(scene, globalParams, instances, materials, primitive, dynamicPrimitives,
                                         materialSampler, pixel, ctx.p(), ctx.ns, sample.wi, sample.dist);
    }
    if (weight <= 0) return;
#endif
    float3 fd, fs;
    bsdf.f(wo, wi, TransportMode.Radiance, fd, fs);
    float3 irradiance = sample.Li * (wi.z * weight / sample.pdf);
    d += fd * irradiance;
    s += fs * irradiance;
}

uint LayerDirect(uint2 pixel, uint frame, uint materialIndex, uint localLights,
                 float3 p, float3 view, float3 n, float3 base, float2 mr, float transmission,
                 bool diffuseOnly, float ior, inout float3 d, inout float3 s, bool receiveShadows = true)
{
    uint queries = 0;
    BasicPBRBSDF bsdf = BasicPBRBSDF(base, mr.y, mr.x, transmission, diffuseOnly, ior);
    quat toLocal = quatRotateToZ(n);
    float3 wo = toLocal.rotate(view);
    LightSampleContext ctx = LightSampleContext(p, n);
    PCG rng = PCG(pixel, frame, materialIndex);
    for (uint j = 0; j < globalParams.lightBVHDistantIndices.count; ++j)
    {
        uint id = GSLoad<uint>(lightBVHLightIndices, globalParams.lightBVHDistantIndices.offset + j);
        LayerLight(id, 1, rng.sample2D(), pixel, ctx, bsdf, toLocal, wo, d, s, queries, receiveShadows);
    }
    if (localLights <= 2)
    {
        for (uint j = 0; j < localLights; ++j)
        {
            uint id = GSLoad<uint>(lightBVHLightIndices, globalParams.lightBVHLightIndices.offset + j);
            LayerLight(id, 1, rng.sample2D(), pixel, ctx, bsdf, toLocal, wo, d, s, queries, receiveShadows);
        }
    }
    else
    {
        uint id;
        float pmf;
        if (SampleFiniteLightSelection(globalParams.lightBVHAnalyticRoot, ctx, rng.sample(), id, pmf))
            LayerLight(id, 1.0f / pmf, rng.sample2D(), pixel, ctx, bsdf, toLocal, wo, d, s, queries, receiveShadows);
    }
    return queries;
}

#if defined(OIT_FULL) || defined(OIT_BACK)
RWStructuredBuffer<uint> frontStats;
#endif
