#ifdef RASTER_PROBES
// Smaller workgroups reduce register pressure in the combined APV shader.
// Skip reduction for up to three analytic lights plus the environment.
// The full-list loop applies the same per-pixel energy cutoff as the tiled path.
static const uint kTileWidth = 8;
bool UseLightTiles() { return globalParams.lights.count > 4; }
#else
static const uint kTileWidth = 16;
bool UseLightTiles()
{
#if RASTER_RT_SHADOWS
    if (globalParams.dbgViewFlags & uint(ViewFlagsBits.RasterSunOnlyShadows))
        return globalParams.lights.count > 4;
#endif
    return true;
}
#endif
static const uint kTileThreadCount = kTileWidth * kTileWidth;
static const uint kTileLightCapacity = 256;
static const float kMinLightDistanceSquared = 1e-8f;

struct TileBounds
{
    float3 minPosition;
    float3 maxPosition;
};

groupshared TileBounds tileBounds[kTileThreadCount];
groupshared uint tileLightCount;
groupshared uint tileLightOverflow;
groupshared uint tileLightIndices[kTileLightCapacity];

// TODO Spot cone culling
bool PointSpotIntersectsAABB(GSLight light, TileBounds bounds)
{
    // With the cutoff disabled, inverse-square lights have no finite influence radius.
    float minIncidentLight = globalParams.rasterMinLightTileIncidentEnergy;
    if (minIncidentLight <= 0.0f)
        return true;

    float3 closest = clamp(light.position, bounds.minPosition, bounds.maxPosition);
    float3 delta = light.position - closest;
    float distanceSquared = dot(delta, delta);
    float peakIntensity = MaxComponent(light.color * light.power);
    float radiusSquared = peakIntensity / minIncidentLight;
    return distanceSquared <= radiusSquared;
}

#if RASTER_RT_SHADOWS
bool ForceHardShadows()
{
    return (globalParams.dbgViewFlags & uint(ViewFlagsBits.ForceRasterHardShadows)) != 0;
}

bool HasSampleableExtent(GSLight light, float3 p)
{
    uint type = GSLightType(light);
    if (type == kGSLightTypeDisk || type == kGSLightTypeRect)
        return true;
    if (light.params.x <= 0)
        return false;
    if (type == kGSLightTypeDirectional)
        return cos(0.5f * light.params.x) < 1.0f;
    // Treat a sphere as punctual when its angular extent rounds away in the float ray intersection.
    return light.params.x * light.params.x > 1e-6f * LengthSquared(light.position - p);
}

bool Shadowed(uint2 pixel, float3 p, float3 n, float3 wi, float distance)
{
    float3 facing = dot(n, wi) >= 0 ? n : -n;
    RayDesc ray;
    ray.Origin = OffsetRay(p + facing * globalParams.rasterRTShadowBias, facing);
    ray.Direction = wi;
    ray.TMin = EPS_TMin;
    ray.TMax = distance;
    if (distance < INF)
    {
        // Aim from the biased origin to the actual emitter sample.
        float3 toEmitter = (p - ray.Origin) + distance * wi;
        float lengthToEmitter = length(toEmitter);
        if (lengthToEmitter <= 2 * EPS_TMin)
            return false;
        ray.Direction = toEmitter / lengthToEmitter;
        ray.TMax = lengthToEmitter - EPS_TMin;
    }
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
    q.TraceRayInline(scene, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, uint(GSRayMask::Geometry), ray);
    while (q.Proceed())
    {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            SceneCandidateCovered(globalParams, instances, materials, staticPrimitives, dynamicPrimitives,
                materialSampler, q.CandidateInstanceID(), q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(),
                ray.Origin + ray.Direction * q.CandidateTriangleRayT(), pixel))
            q.CommitNonOpaqueTriangleHit();
    }
    return q.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}
#endif

void CullLights(uint groupIndex, bool hasSurface, float3 p)
{
    if (groupIndex == 0u) {
        tileLightCount = 0u;
        tileLightOverflow = 0u;
    }
    tileBounds[groupIndex].minPosition = hasSurface ? p : float3(INF);
    tileBounds[groupIndex].maxPosition = hasSurface ? p : float3(-INF);
    GroupMemoryBarrierWithGroupSync();

    for (uint stride = kTileThreadCount / 2u; stride > 0u; stride >>= 1u) {
        if (groupIndex < stride) {
            tileBounds[groupIndex].minPosition =
                min(tileBounds[groupIndex].minPosition, tileBounds[groupIndex + stride].minPosition);
            tileBounds[groupIndex].maxPosition =
                max(tileBounds[groupIndex].maxPosition, tileBounds[groupIndex + stride].maxPosition);
        }
        GroupMemoryBarrierWithGroupSync();
    }

    TileBounds bounds = tileBounds[0];
    bool tileHasSurface = bounds.minPosition.x <= bounds.maxPosition.x;
    for (uint lightIndex = groupIndex; lightIndex < globalParams.lights.count;
         lightIndex += kTileThreadCount) {
        GSLight light = GSLoad<GSLight>(lights, globalParams.lights.offset + lightIndex);
        uint lightType = GSLightType(light);
        if (lightType == kGSLightTypeEnvironment || !any(light.color * light.power > 0.0f))
            continue;

        bool intersects = tileHasSurface;
        if (intersects && (lightType == kGSLightTypePoint || lightType == kGSLightTypeSpot))
            intersects = PointSpotIntersectsAABB(light, bounds);
        if (!intersects)
            continue;

        uint slot;
        InterlockedAdd(tileLightCount, 1u, slot);
        if (slot < kTileLightCapacity)
            tileLightIndices[slot] = lightIndex;
        else
            InterlockedOr(tileLightOverflow, 1u);
    }
    GroupMemoryBarrierWithGroupSync();
}

struct DirectLighting
{
    float3 diffuse;
    float3 specular;
    float distance;
    float visibility;
};

// A full static lightmap owns the diffuse response of its participating lights.
// Keep the same light samples and visibility for the view-dependent lobe.
bool BakedDiffuse(bool fullReceiver, GSLight light)
{
    return fullReceiver && GSLightHasFlag(light, uint(GSLightFlagsBits.BakedDiffuse));
}

#if RASTER_RT_SHADOWS
void AccumulateEmitter(uint2 pixel, LightSampleContext ctx, GSLight light, LightLiSample sample,
                       float invSelectionPMF, quat toLocal, float3 wo, BasicPBRBSDF bsdf, bool fullReceiver,
                       inout float3 diffuse, inout float3 specular, inout float distance,
                       inout float visible, inout float rays)
{
    float3 wi = toLocal.rotate(sample.wi);
    if (sample.pdf <= 0 || !SameHemisphere(wo, wi))
        return;
    float3 fd = bsdf.EvalDiffuseResponse(wo, wi);
    float3 fs = bsdf.EvalSpecular(wo, wi);
    float3 weighted = sample.Li * (AbsCosTheta(wi) * invSelectionPMF / sample.pdf);
    if (GSLightHasFlag(light, uint32_t(GSLightFlagsBits.UseShadow)))
    {
        bool blocked = Shadowed(pixel, ctx.p(), ctx.ns, sample.wi, sample.dist);
        if (blocked) weighted = 0;
        visible += blocked ? 0 : 1;
        rays += 1;
    }
    distance = min(sample.dist, 65504.0f);
    if (!BakedDiffuse(fullReceiver, light))
        diffuse += fd * weighted;
    specular += fs * weighted;
}
#endif

DirectLighting EvaluateDirect(uint2 tid, float3 p, float3 normalWS, float3 v,
                              float3 baseColor, float metallic, float roughness, bool diffuseOnly, bool fullReceiver)
{
    float3 Ld = 0, Ls = 0;
    float hitDistance = 0;
    float visible = 0, rays = 0;
    // Direct lighting from scene lights
    quat toLocal = quatRotateToZ(normalWS);
    float3 wo = toLocal.rotate(v);

    BasicPBRBSDF bsdf = BasicPBRBSDF(baseColor, metallic, roughness, 0.0f, diffuseOnly);

    bool useFullLightList = true;
    if (UseLightTiles())
        useFullLightList = tileLightOverflow != 0u;
    uint lightCount = useFullLightList ? globalParams.lights.count : min(tileLightCount, kTileLightCapacity);
#if RASTER_RT_SHADOWS
    PCG rng = PCG(tid, globalParams.frameNumber, 2u);
    uint sampledCount = 0;
    uint selectedIndex = 0;
#endif
    for (uint li = 0; li < lightCount; li++) {
        uint lightIndex = useFullLightList ? li : tileLightIndices[li];
        GSLight gl = GSLoad<GSLight>(lights, globalParams.lights.offset + lightIndex);
        uint32_t lightType = GSLightType(gl);
        if (lightType == kGSLightTypeEnvironment) // Environment: handled as IBL below.
            continue;
#if RASTER_RT_SHADOWS
        // Keep the original type for the point/spot energy cutoff below.
        gl = RasterLightForView(gl, lightIndex, p, globalParams.dbgViewFlags);
#endif
        float3 lightColor = gl.color * gl.power;
        if (!any(lightColor > 0.0f)) continue;

#if RASTER_RT_SHADOWS
        if (HasSampleableExtent(gl, p))
        {
            // Select one finite emitter uniformly from the tile, including overflow tiles.
            // Match the per-pixel cutoff used by the tile bounds for point and spot lights.
            if ((lightType == kGSLightTypePoint || lightType == kGSLightTypeSpot) &&
                MaxComponent(lightColor) < globalParams.rasterMinLightTileIncidentEnergy * LengthSquared(gl.position - p))
                continue;
            ++sampledCount;
            if (rng.sample() * float(sampledCount) < 1)
                selectedIndex = lightIndex;
            continue;
        }
#endif
        float3 l;
        float atten = 1.0f;
        float lightDist = INF;
        if (lightType == kGSLightTypeDirectional) { // Directional
            l = -gl.direction;
        } else { // Point or Spot
            float3 toLight = gl.position - p;
            float dist2 = dot(toLight, toLight);
            if (dist2 < kMinLightDistanceSquared) continue;
            float dist = sqrt(dist2);
            l = toLight / dist;
            lightDist = dist;
            atten = 1.0f / dist2;
            if (lightType == kGSLightTypeSpot) { // Spot
                float cosTheta = dot(gl.direction, -l);
                if (cosTheta < gl.params.z) continue;
                if (cosTheta < gl.params.y) {
                    float delta = (cosTheta - gl.params.z) / (gl.params.y - gl.params.z);
                    atten *= (delta * delta) * (delta * delta);
                }
            }
            // Use the same scene-linear cutoff with either the tile list or the overflow full-list path.
            if ((lightType == kGSLightTypePoint || lightType == kGSLightTypeSpot) &&
                globalParams.rasterMinLightTileIncidentEnergy > 0.0f &&
                MaxComponent(lightColor) * atten < globalParams.rasterMinLightTileIncidentEnergy)
                continue;
        }

        float3 wi = toLocal.rotate(l);
        if (!SameHemisphere(wo, wi))
            continue;
        float3 fd;
        float3 fs;
#if RASTER_RT_SHADOWS
        fd = bsdf.EvalDiffuseResponse(wo, wi);
        fs = bsdf.EvalSpecular(wo, wi);
#else
        bsdf.f(wo, wi, TransportMode::Radiance, fd, fs);
#endif
        float vis = 1.0f;
#if RASTER_RT_SHADOWS
        if (GSLightHasFlag(gl, uint32_t(GSLightFlagsBits.UseShadow))) {
            vis = Shadowed(tid, p, normalWS, l, lightDist) ? 0.0f : 1.0f;
            visible += vis;
            rays += 1;
            hitDistance = min(lightDist, hitDistance > 0 ? hitDistance : 65504.0f);
        }
#endif
        float3 lightContrib = AbsCosTheta(wi) * vis * lightColor * atten;
        if (!BakedDiffuse(fullReceiver, gl))
            Ld += fd * lightContrib;
        Ls += fs * lightContrib;
    }

#if RASTER_RT_SHADOWS
    if (sampledCount > 0)
    {
        GSLight emitter = GSLoad<GSLight>(lights, globalParams.lights.offset + selectedIndex);
        LightSampleContext ctx = LightSampleContext(p, normalWS);
        AccumulateEmitter(tid, ctx, emitter, SampleAnalyticLight(emitter, ctx, rng.sample2D()), float(sampledCount),
                          toLocal, wo, bsdf, fullReceiver, Ld, Ls, hitDistance, visible, rays);
    }
#endif
    DirectLighting result;
    result.diffuse = Ld;
    result.specular = Ls;
    result.distance = hitDistance;
    result.visibility = rays > 0 ? visible / rays : 1;
    return result;
}
