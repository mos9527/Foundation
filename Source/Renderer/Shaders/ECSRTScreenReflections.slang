import ICommon;
import IFlags;
import IMath;
import IBSDF;
import IBxDF;
import IScreenSpace;
import ISceneRay;

uniform UBO globalParams;
RaytracingAccelerationStructure scene;
ByteAddressBuffer instances;
ByteAddressBuffer materials;
ByteAddressBuffer staticPrimitives;
ByteAddressBuffer dynamicPrimitives;
Texture2D<float4> RT0;
Texture2D<float4> RT1;
Texture2D<float> depth;
Texture2D<uint> instanceID;
Texture2D<float4> sourceDiffuse;
Texture2D<float4> sourceSpecular;
Texture2D<float4> environmentSpecular;
Texture2D<float4> sceneRadiance;
SamplerState radianceSampler;
SamplerState materialSampler;
RWTexture2D<float4> outputSpecular;

struct ReflectionPushConstants
{
    float maxDistance;
    float originBias;
    float relativeDepthTolerance;
    float coneScale;
    float maxRoughness;
    float screenFade;
    float strength;
    uint mipLevels;
};
[[vk::push_constant]] ReflectionPushConstants pc;

float3 SampleScreenRadiance(float2 uv, float footprintPixels)
{
    float fullResolutionLOD = max(log2(max(footprintPixels, 1.0f)), 0.0f);
    uint baseWidth, baseHeight;
    sceneRadiance.GetDimensions(baseWidth, baseHeight);
    // Base cells correspond to aligned 2x2 full-res quads, including a partial final cell.
    float2 pyramidUV = uv * float2(globalParams.fbWidth, globalParams.fbHeight) /
        (2.0f * float2(baseWidth, baseHeight));
    // GGX-prefiltered level m has lobe diameter 2^(m+1) full-res pixels.
    // This is a spatial footprint lookup, not the environment map's roughness-to-mip mapping.
    float lod = clamp(fullResolutionLOD - 1.0f, 0.0f, float(pc.mipLevels - 1u));
    float3 filtered = sceneRadiance.SampleLevel(radianceSampler, pyramidUV, lod).rgb;
    if (fullResolutionLOD < 1.0f)
    {
        float3 sharp = sourceDiffuse.SampleLevel(radianceSampler, uv, 0.0f).rgb +
                       sourceSpecular.SampleLevel(radianceSampler, uv, 0.0f).rgb;
        return lerp(sharp, filtered, fullResolutionLOD);
    }
    return filtered;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 extent = uint2(uint(globalParams.fbWidth), uint(globalParams.fbHeight));
    if (any(pixel >= extent))
        return;
    float3 originalSpecular = sourceSpecular.Load(int3(pixel, 0)).rgb;
    // Seed the exact existing environment/direct result before any rejection.
    outputSpecular[pixel] = float4(originalSpecular, 1.0f);
    float deviceDepth = depth.Load(int3(pixel, 0));
    float4 baseRoughness = RT0.Load(int3(pixel, 0));
    float roughness = baseRoughness.a;
    if (deviceDepth <= EPS || roughness >= pc.maxRoughness || pc.strength <= 0.0f ||
        (globalParams.dbgMaterialFlags & uint32_t(MaterialFlagsBits.DbgDiffuseOnly)) != 0u)
        return;

    float4 normalMetallic = RT1.Load(int3(pixel, 0));
    float3 normal = unpackUnitOctahedralSnorm(normalMetallic.xy * 2.0f - 1.0f);
    float3 position = ReconstructScreenPosition(pixel, deviceDepth, float2(extent), globalParams.inverseViewProj);
    float3 viewDirection = normalize(globalParams.camPosition.xyz - position);
    float NoV = dot(normal, viewDirection);
    if (NoV <= 0.0f)
        return;
    RayDesc ray;
    ray.Direction = normalize(reflect(-viewDirection, normal));
    ray.Origin = OffsetRay(position + normal * pc.originBias, normal);
    ray.TMin = EPS_TMin;
    ray.TMax = pc.maxDistance;
    SceneRayHit hit = TraceSceneClosest(scene, ray, globalParams, instances, materials,
                                       staticPrimitives, dynamicPrimitives, materialSampler, pixel);
    // Misses AND unavailable screen radiance fall back to the prefiltered environment already in lighting.
    ScreenHit screen;
    if (!ProjectVisibleSceneHit(hit, ray.Direction, pixel, globalParams, instanceID, depth, RT1,
                                pc.relativeDepthTolerance, pc.screenFade, screen))
        return;

    float4 sourceClip = mul(globalParams.proj, mul(globalParams.view, float4(position, 1.0f)));
    float initialRadius = PixelWorldSize(sourceClip.w, globalParams, extent) * 0.5f;
    // GGX alpha=roughness^2 describes half-vector slopes; reflection doubles the
    // small-angle lobe width. Match that width to the image-plane GGX prefilter.
    float coneRadius = initialRadius + 2.0f * hit.distance * roughness * roughness * pc.coneScale;
    float footprint = 2.0f * coneRadius / max(screen.pixelWorldSize, 1e-6f);
    // Approximate the major axis of the cone's footprint on a grazing hit surface.
    footprint /= max(abs(dot(screen.normal, -ray.Direction)), 0.2f);
    float confidence = screen.confidence;
    confidence *= 1.0f - smoothstep(max(pc.maxRoughness - 0.1f, 0.0f), pc.maxRoughness, roughness);
    confidence *= pc.strength;

    float3 F0 = lerp(float3(F0FromIor(1.5f)), baseRoughness.rgb, normalMetallic.z);
    float2 lut = SampleGGXLutE(globalParams.ggxLutEIndex, saturate(NoV), roughness);
    float3 weight = F0 * lut.x + (1.0f - F0) * lut.y;
    float3 screenReflection = SampleScreenRadiance(screen.uv, footprint) * weight;
    float3 oldEnvironment = environmentSpecular.Load(int3(pixel, 0)).rgb;
    // Replace only indirect environment specular. Direct highlights remain untouched.
    float3 directSpecular = max(originalSpecular - oldEnvironment, 0.0f);
    outputSpecular[pixel] = float4(directSpecular + lerp(oldEnvironment, screenReflection, confidence), 1.0f);
}
