import ICommon;
import IGPUScene;
import IBindless;
import IFlags;
import IMath;
import IBxDF;
import ISceneRay;

public struct RasterDiffuseSettings
{
    public uint bounces;
    public uint samples;
    public float maxDistance;
    public float originBias;
    public float depthTolerance;
    public float screenFade;
    public float strength;
};

public static const float kScreenRadianceMax = 65504.0f;

public uniform UBO globalParams;
public Texture2D<float4> RT0;
public Texture2D<float4> RT1;
public Texture2D<float> depth;
public Texture2D<float> ambientOcclusion;
public ByteAddressBuffer lights;
public Texture2D<float4> baseDiffuse;

public float3 SurfaceDiffuse(int3 tap, Texture2D<float4> directDiffuse, bool separateDirect)
{
    float3 diffuse = baseDiffuse.Load(tap).rgb;
    if (separateDirect)
        diffuse += directDiffuse.Load(tap).rgb;
    return diffuse;
}
public RaytracingAccelerationStructure scene;
public ByteAddressBuffer instances;
public ByteAddressBuffer materials;
public ByteAddressBuffer staticPrimitives;
public ByteAddressBuffer dynamicPrimitives;
public Texture2D<uint> instanceID;
public SamplerState materialSampler;

public float3 ScreenDiffuseAlbedo(float4 baseRoughness, float4 normalMetallic)
{
    // Match the diffuse environment term in ECSLighting (Lambertian screen-transport approximation).
    return saturate(baseRoughness.rgb) * (1.0f - saturate(normalMetallic.z));
}

public float3 ScreenEnvironmentIrradiance(float3 normal)
{
    if (globalParams.lights.count == 0u)
        return float3(0.0f);
    GSLight env = GSLoad<GSLight>(lights, globalParams.lights.offset);
    float3 tint = env.color * env.power;
    bool hasMap = globalParams.hasEnvMap != 0u &&
                  GSLightHasFlag(env, uint32_t(GSLightFlagsBits.EnvironmentMap));
    // SH coefficients already include the Lambertian convolution / pi, like ECSLighting.
    return hasMap ? SHIrradiance(globalParams.envSHCoeffs, normal, radians(env.params.x)) * tint : tint;
}

public float3 ScreenEnvironmentRadiance(SamplerState environmentSampler, float3 direction)
{
    if (globalParams.lights.count == 0u)
        return float3(0.0f);
    GSLight env = GSLoad<GSLight>(lights, globalParams.lights.offset);
    float3 tint = env.color * env.power;
    if (globalParams.hasEnvMap == 0u ||
        !GSLightHasFlag(env, uint32_t(GSLightFlagsBits.EnvironmentMap)))
        return tint;
    float azimuth = env.params.x * (Pi / 180.0f);
    return gTextures2D[NonUniformResourceIndex(globalParams.envMapTextureIndex)]
        .SampleLevel(environmentSampler, EnvMapDirToUV(direction, azimuth), 0.0f).rgb * tint;
}

public float3 RasterDiffuseAmbient(uint2 pixel, float3 normal)
{
    return ambientOcclusion.Load(int3(pixel, 0)) * ScreenEnvironmentIrradiance(normal);
}

public float3 ComposeDiffuse(float strength, float3 base, float3 albedo, float3 incident, float3 ambient)
{
    return max(base + strength * albedo * (incident - ambient), 0);
}

public bool TraceVisibleSurface(uint2 sourcePixel, float3 p, float3 n, float3 direction, float bias, float maxDistance,
                                float depthTolerance, float screenFade, out SceneRayHit hit, out ScreenHit screen)
{
    RayDesc ray;
    ray.Origin = OffsetRay(p + n * bias, n);
    ray.Direction = direction;
    ray.TMin = EPS_TMin;
    ray.TMax = maxDistance;
    hit = TraceSceneClosest(scene, ray, globalParams, instances, materials,
                            staticPrimitives, dynamicPrimitives, materialSampler, sourcePixel);
    return ProjectVisibleSceneHit(hit, direction, sourcePixel, globalParams, instanceID, depth, RT1,
                                  depthTolerance, screenFade, screen);
}

// Return incident diffuse lighting before receiver albedo, and the first segment length for RELAX.
public float4 TraceDiffusePath(RasterDiffuseSettings settings, uint2 pixel, float3 p, float3 n,
                              float3 ambient, float2 sample, inout PCG rng, Texture2D<float4> directDiffuse, bool separateDirect)
{
    float3 incident = 0;
    float3 weight = 1;
    float firstDistance = kScreenRadianceMax;
    for (uint bounce = 0; bounce < settings.bounces; ++bounce)
    {
        float3 direction = quatRotateToZ(n).conjugate().rotate(SampleCosineHemisphere(sample));
        SceneRayHit hit;
        ScreenHit screen;
        bool visible = TraceVisibleSurface(pixel, p, n, direction, settings.originBias, settings.maxDistance,
                                           settings.depthTolerance, settings.screenFade, hit, screen);
        if (bounce == 0 && hit.valid)
            firstDistance = min(hit.distance, kScreenRadianceMax);
        if (!visible)
        {
            incident += weight * ambient;
            break;
        }
        incident += weight * (1 - screen.confidence) * ambient;
        weight *= screen.confidence;
        int3 tap = int3(screen.pixel, 0);
        float3 surfaceLighting = SurfaceDiffuse(tap, directDiffuse, separateDirect);
        if (bounce + 1 == settings.bounces)
        {
            incident += weight * surfaceLighting;
            break;
        }
        // Keep direct light and emission at the hit. The next ray estimates its diffuse environment term.
        float3 albedo = ScreenDiffuseAlbedo(RT0.Load(tap), RT1.Load(tap));
        ambient = RasterDiffuseAmbient(screen.pixel, screen.normal);
        incident += weight * max(surfaceLighting - albedo * ambient, 0);
        weight *= albedo;
        if (!any(weight > 0))
            break;
        pixel = screen.pixel;
        p = hit.position;
        n = screen.normal;
        sample = rng.sample2D();
    }
    return float4(incident, firstDistance);
}

public float4 TraceDiffuse(RasterDiffuseSettings settings, uint2 pixel, float3 p, float3 n, float3 ambient,
                           Texture2D<float4> directDiffuse, bool separateDirect)
{
    PCG rng = PCG(pixel, globalParams.frameNumber, 0u);
    float4 signal = 0;
    for (uint i = 0; i < settings.samples; ++i)
    {
        float2 sample = rng.sample2D();
        sample.x = (i + sample.x) / float(settings.samples);
        signal += TraceDiffusePath(settings, pixel, p, n, ambient, sample, rng, directDiffuse, separateDirect);
    }
    return signal / float(settings.samples);
}
