import IGPUScene;
import IBindless;
import ICommon;
import IBxDF;
import IBSDF;
import IFlags;
import IMath;
import IScreenSpace;
import ILight;
import IAnalyticLight;
import ISceneRay;
[[SpecializationConstant]] int flags;

uniform UBO globalParams;
ByteAddressBuffer lights;
Texture2D<float4> RT0;
Texture2D<float4> RT1;
Texture2D<float4> RT2;
Texture2D<float> depth;
Texture2D<float> ambientOcclusion;
RWTexture2D<float4> diffuseOutput;
RWTexture2D<float4> specularOutput;
#ifndef RASTER_RT_SHADOWS
#define RASTER_RT_SHADOWS 1
#endif
#ifndef RASTER_SEPARATE_DIRECT
#define RASTER_SEPARATE_DIRECT 0
#endif
#ifndef RASTER_REFLECTIONS
#define RASTER_REFLECTIONS 0
#endif
#if RASTER_RT_SHADOWS
RaytracingAccelerationStructure AS;
ByteAddressBuffer instances;
ByteAddressBuffer materials;
ByteAddressBuffer staticPrimitives;
ByteAddressBuffer dynamicPrimitives;
SamplerState materialSampler;
#endif
#if RASTER_SEPARATE_DIRECT
RWTexture2D<float4> sampledDiffuseOutput;
RWTexture2D<float4> sampledSpecularOutput;
#endif
#if RASTER_REFLECTIONS
RWTexture2D<float4> environmentSpecularOutput;
#endif

static const uint kMeshMask = 0x01;
static const uint kCurveMask = 0x04;
static const uint kTileWidth = 16;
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
bool HasSampleableExtent(GSLight light, uint type, float3 p)
{
    if (type == kGSLightTypeDisk || type == kGSLightTypeRect)
        return true;
    if (light.params.x <= 0)
        return false;
    if (type == kGSLightTypeDirectional)
        return cos(0.5f * light.params.x) < 1.0f;
    // Treat a sphere as punctual when its angular extent rounds away in the float ray intersection.
    return light.params.x * light.params.x > 1e-6f * LengthSquared(light.position - p);
}

float ShadowVisibility(uint2 pixel, float3 p, float3 n, float3 wi, float distance)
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
            return 1.0f;
        ray.Direction = toEmitter / lengthToEmitter;
        ray.TMax = lengthToEmitter - EPS_TMin;
    }
    float visibility = 1.0f;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_FORCE_NON_OPAQUE> q;
    q.TraceRayInline(AS, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, kMeshMask | kCurveMask, ray);
    while (q.Proceed())
    {
        float transmission;
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            SceneCandidateCovered(globalParams, instances, materials, staticPrimitives, dynamicPrimitives,
                materialSampler, q.CandidateInstanceID(), q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(),
                ray.Origin + ray.Direction * q.CandidateTriangleRayT(), pixel, transmission, true))
        {
            if (transmission > 0) visibility *= transmission;
            else q.CommitNonOpaqueTriangleHit();
        }
    }
    return q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 0.0f : visibility;
}
#endif

float EnvLightAzimuth()
{
    return GSLoad<GSLight>(lights, globalParams.lights.offset).params.x / 180.0f * Pi;
}

float3 EnvLightTint()
{
    GSLight gl = GSLoad<GSLight>(lights, globalParams.lights.offset);
    return gl.color * gl.power;
}

float ReflectionMipFromRoughness(float roughness, uint32_t numMips)
{
    const float kRoughestMip = 1.0f;
    const float kScale = 1.2f;
    float levelFrom1x1 = kRoughestMip - kScale * log2(max(roughness, 0.001f));
    return float(numMips - 1u) - levelFrom1x1;
}

[shader("compute")]
[numthreads(kTileWidth, kTileWidth, 1)]
void main(uint2 tid: SV_DispatchThreadID, uint groupIndex: SV_GroupIndex) {
    bool validPixel = tid.x < globalParams.fbWidth && tid.y < globalParams.fbHeight;
    float4 color0 = 0.0f;
    float4 color1 = 0.0f;
    float4 color2 = 0.0f;
    float ndcDepth = 0.0f;
    if (validPixel) {
        color0 = RT0.Load(uint3(tid,0));
        color1 = RT1.Load(uint3(tid,0));
        color2 = RT2.Load(uint3(tid,0));
        ndcDepth = depth.Load(uint3(tid,0));
    }

    bool hasSurface = validPixel && ndcDepth > EPS;
    float3 p = 0.0f;
    if (hasSurface)
        p = ReconstructScreenPosition(tid, ndcDepth, float2(globalParams.fbWidth, globalParams.fbHeight),
                                      globalParams.inverseViewProj);

    const uint bypassLightingFlags = uint32_t(ViewFlagsBits.BaseColor) | uint32_t(ViewFlagsBits.Meshlet) |
                                     uint32_t(ViewFlagsBits.TextureLOD) | uint32_t(ViewFlagsBits.Normal) |
                                     uint32_t(ViewFlagsBits.Matcap) | uint32_t(ViewFlagsBits.Position);
    bool showLightTiles = (flags & uint32_t(ViewFlagsBits.LightTiles)) != 0;
    if (showLightTiles || (flags & bypassLightingFlags) == 0) {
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

    if (!validPixel)
        return;

#if RASTER_SEPARATE_DIRECT
    sampledDiffuseOutput[tid] = 0;
    sampledSpecularOutput[tid] = 0;
#endif
    if (showLightTiles) {
        float load = saturate(log2(float(tileLightCount) + 1.0f) / log2(float(kTileLightCapacity) + 1.0f));
        float3 tileColor = lerp(float3(0.0f, 0.08f, 0.35f), float3(0.0f, 1.0f, 0.15f),
                                saturate(load * 2.0f));
        tileColor = lerp(tileColor, float3(1.0f, 0.05f, 0.0f), saturate(load * 2.0f - 1.0f));
        if (tileLightOverflow != 0u)
            tileColor = float3(1.0f, 0.0f, 1.0f);
        if ((tid.x & (kTileWidth - 1u)) == 0u || (tid.y & (kTileWidth - 1u)) == 0u)
            tileColor *= 0.2f;
        diffuseOutput[tid] = float4(tileColor, 1.0f);
        specularOutput[tid] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        return;
    }

    float3 baseColor = color0.xyz;
    if (ndcDepth <= EPS) {
        diffuseOutput[tid] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        float3 envLight = EnvLightTint();
        if (globalParams.hasEnvMap != 0u &&
            GSLightHasFlag(GSLoad<GSLight>(lights, globalParams.lights.offset), uint32_t(GSLightFlagsBits.EnvironmentMap))) {
            float2 uvNdc = (tid.xy + 0.5f) / float2(globalParams.fbWidth, globalParams.fbHeight);
            float4 ndcFar = float4(uvNdc.x * 2.0f - 1.0f, 1.0f - uvNdc.y * 2.0f, 1.0f, 1.0f);
            float4 wsFar = mul(globalParams.inverseViewProj, ndcFar);
            float3 dir = -SurfaceToCamera(globalParams, wsFar.xyz / wsFar.w);
            float azimuth = EnvLightAzimuth();
            float3 Le = gTextures2D[NonUniformResourceIndex(globalParams.envMapTextureIndex)]
                           .SampleLevel(gLutSampler, EnvMapDirToUV(dir, azimuth), 0).xyz;
            envLight = Le * EnvLightTint();
        }
        specularOutput[tid] = float4(envLight, 1.0f);
        return;
    }

    float3 normalWS = unpackUnitOctahedralSnorm(color1.xy * 2.0f - 1.0f);

    float metallic = color1.z;
    float roughness = color0.w;
    float3 emissive = color2.xyz;

    if ((flags & (uint32_t(ViewFlagsBits.BaseColor) | uint32_t(ViewFlagsBits.Meshlet) |
                  uint32_t(ViewFlagsBits.TextureLOD))) != 0) {
        // Meshlet and Texture LOD are passed down to GBuffer RT0.
        diffuseOutput[tid] = float4(baseColor, 1.0f);
        specularOutput[tid] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        return;
    } else if ((flags & uint32_t(ViewFlagsBits.Normal)) != 0) {
        diffuseOutput[tid] = float4(normalWS * 0.5f + 0.5f, 1.0f);
        specularOutput[tid] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        return;
    } else if ((flags & uint32_t(ViewFlagsBits.Matcap)) != 0) {
        // https://projects.blender.org/blender/blender/src/commit/e1d15b8920616df11437fd24189064275995b6f6/source/blender/draw/engines/workbench/shaders/workbench_matcap.bsl.hh#L13
        float3 normalVS = normalize(mul((float3x3)globalParams.view, normalWS));
        float2 uv = saturate(normalVS.xy * 0.496f + 0.5f);
        uv.y = 1.0 - uv.y; // Vulkan UV coords
        float3 matcap = float3(1.0f, 1.0f, 1.0f);
        if (globalParams.matcapTextureIndex != ~0u)
            matcap = gTextures2D[NonUniformResourceIndex(globalParams.matcapTextureIndex)].SampleLevel(gLutSampler, uv, 0.0f).xyz;
        diffuseOutput[tid] = float4(matcap * baseColor, 1.0f);
        specularOutput[tid] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        return;
    } else if ((flags & uint32_t(ViewFlagsBits.Position)) != 0) {
        diffuseOutput[tid] = float4(p.xyz, 1.0f);
        specularOutput[tid] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        return;
    } else {
        float3 v = SurfaceToCamera(globalParams, p);

        float3 Ld = 0;
        float3 Ls = 0;

        // Direct lighting from scene lights
        quat toLocal = quatRotateToZ(normalWS);
        float3 wo = toLocal.rotate(v);

        bool diffuseOnly = (globalParams.dbgMaterialFlags & uint32_t(MaterialFlagsBits.DbgDiffuseOnly)) != 0u;
        BasicPBRBSDF bsdf = BasicPBRBSDF(baseColor, metallic, roughness, 0.0f, diffuseOnly);

        bool useFullLightList = tileLightOverflow != 0u;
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
            float3 lightColor = gl.color * gl.power;
            if (!any(lightColor > 0.0f)) continue;
            if (lightType == kGSLightTypeEnvironment) // Environment: handled as IBL below.
                continue;

#if RASTER_RT_SHADOWS
            if ((flags & uint32_t(ViewFlagsBits.EnableRasterRTShadows)) != 0 &&
                HasSampleableExtent(gl, lightType, p))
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
            bsdf.f(wo, wi, TransportMode::Radiance, fd, fs);
            float vis = 1.0f;
#if RASTER_RT_SHADOWS
            if ((flags & uint32_t(ViewFlagsBits.EnableRasterRTShadows)) != 0 &&
                GSLightHasFlag(gl, uint32_t(GSLightFlagsBits.UseShadow))) {
                vis = ShadowVisibility(tid, p, normalWS, l, lightDist);
            }
#endif
            float3 lightContrib = AbsCosTheta(wi) * vis * lightColor * atten;
            Ld += fd * lightContrib;
            Ls += fs * lightContrib;
        }

#if RASTER_RT_SHADOWS
        if (sampledCount > 0)
        {
            GSLight emitter = GSLoad<GSLight>(lights, globalParams.lights.offset + selectedIndex);
            LightLiSample sample = SampleAnalyticLight(emitter, LightSampleContext(p, normalWS), rng.sample2D());
            float3 wi = toLocal.rotate(sample.wi);
            if (sample.pdf > 0 && SameHemisphere(wo, wi))
            {
                float3 fd, fs;
                bsdf.f(wo, wi, TransportMode::Radiance, fd, fs);
                float3 weighted = sample.Li * (AbsCosTheta(wi) * float(sampledCount) / sample.pdf);
                if (GSLightHasFlag(emitter, uint32_t(GSLightFlagsBits.UseShadow)))
                    weighted *= ShadowVisibility(tid, p, normalWS, sample.wi, sample.dist);
#if RASTER_SEPARATE_DIRECT
                float distance = min(sample.dist, 65504.0f);
                sampledDiffuseOutput[tid] = float4(clamp(fd * weighted, 0, 65504), distance);
                sampledSpecularOutput[tid] = float4(clamp(fs * weighted, 0, 65504), distance);
#else
                Ld += fd * weighted;
                Ls += fs * weighted;
#endif
            }
        }
#endif
        float3 envTint = EnvLightTint();
        bool envHasEnvMap = globalParams.hasEnvMap != 0u &&
            GSLightHasFlag(GSLoad<GSLight>(lights, globalParams.lights.offset), uint32_t(GSLightFlagsBits.EnvironmentMap));
        float3 diffuseAlbedo = baseColor * (1.0f - metallic);
        float ao = (flags & uint32_t(ViewFlagsBits.EnableRasterAmbientOcclusion)) != 0
                     ? ambientOcclusion.Load(uint3(tid, 0))
                     : 1.0f;
        if (envHasEnvMap)
            Ld += ao * diffuseAlbedo * SHIrradiance(globalParams.envSHCoeffs, normalWS, EnvLightAzimuth()) * envTint;
        else
            Ld += ao * diffuseAlbedo * envTint;

        float3 environmentSpecular = 0;
        if (!diffuseOnly) {
            float NoV = clamp(dot(normalWS, v), 0.0f, 1.0f);
            float3 F0 = lerp(float3(F0FromIor(1.5f)), baseColor, metallic);
            float2 lutE = SampleGGXLutE(globalParams.ggxLutEIndex, NoV, roughness);
            float3 F = F0 * lutE.x + (1.0f - F0) * lutE.y;
            if (envHasEnvMap) {
                float3 R = 2.0f * NoV * normalWS - v;
                float mip = ReflectionMipFromRoughness(roughness, globalParams.envMapPrefilteredMips);
                float azimuth = EnvLightAzimuth();
                float3 prefiltered = gTextures2D[NonUniformResourceIndex(globalParams.envMapTextureIndex)]
                                         .SampleLevel(gLutSampler, EnvMapDirToUV(R, azimuth), mip).xyz;
                environmentSpecular = prefiltered * envTint * F;
            } else
                environmentSpecular = envTint * F;
            Ls += environmentSpecular;
        }

#if RASTER_REFLECTIONS
        environmentSpecularOutput[tid] = float4(environmentSpecular, 1.0f);
#endif
        Ld += emissive;

        diffuseOutput[tid] = float4(Ld, 1.0f);
        specularOutput[tid] = float4(Ls, 1.0f);
    }
}
