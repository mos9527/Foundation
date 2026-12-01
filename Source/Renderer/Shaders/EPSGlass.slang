import ICommon;
import IFlags;
import IGPUScene;
import IBindless;
import IBxDF;
import ILight;
import IAnalyticLight;
import IMath;
import IRasterGlass;
import IScreenSpace;

[[SpecializationConstant]] uint flags;
uniform UBO globalParams;
ByteAddressBuffer materials, lights;
Texture2D<float4> opaqueDiffuse, opaqueSpecular;
Texture2D<float> opaqueDepth;
SamplerState textureSampler;

float4 MaterialTexture(uint index, float2 uv)
{
    if ((flags & uint(ViewFlagsBits.ForceTextureLOD0)) != 0)
        return gTextures2D[NonUniformResourceIndex(index)].SampleLevel(textureSampler, uv, 0);
    return gTextures2D[NonUniformResourceIndex(index)].Sample(textureSampler, uv);
}

float3 Environment(float3 direction, float roughness, GSLight env)
{
    float3 tint = env.color * env.power;
    if (globalParams.hasEnvMap != 0 && GSLightHasFlag(env, uint(GSLightFlagsBits.EnvironmentMap)))
        tint *= gTextures2D[NonUniformResourceIndex(globalParams.envMapTextureIndex)].SampleLevel(
            textureSampler, EnvMapDirToUV(direction, radians(env.params.x)),
            roughness * max(float(globalParams.envMapPrefilteredMips) - 1.0f, 0.0f)).rgb;
    return tint;
}

// March against immutable opaque depth. Refine a crossing and reject silhouettes whose depth jumps
// in front of the ray. Both reflections and refractions can leave the screen.
float3 TraceOpaqueScreen(float3 origin, float3 direction, float roughness, GSLight env)
{
    float2 extent = float2(globalParams.fbWidth, globalParams.fbHeight);
    float viewZ = -mul(globalParams.view, float4(origin, 1)).z;
    float stepSize = max(0.002f, viewZ / (extent.y * max(abs(globalParams.proj[1][1]), 1e-4f)));
    float t = stepSize;
    float previous = 0;
    for (int i = 0; i < 48; i++)
    {
        float2 uv;
        float w;
        float3 p = origin + t * direction;
        if (!ProjectScreenPosition(p, globalParams.view, globalParams.proj, uv, w))
            break;
        uint2 pixel = uint2(uv * extent);
        float z = opaqueDepth[pixel];
        float4 clip = mul(globalParams.proj, mul(globalParams.view, float4(p, 1)));
        if (z > 0 && clip.z / clip.w <= z)
        {
            float lo = previous, hi = t;
            for (int j = 0; j < 5; j++)
            {
                float mid = 0.5f * (lo + hi);
                float4 q = mul(globalParams.proj, mul(globalParams.view, float4(origin + mid * direction, 1)));
                uint2 probe = min(uint2(saturate(q.xy / q.w * float2(0.5f, -0.5f) + 0.5f) * extent), uint2(extent) - 1);
                if (q.z / q.w <= opaqueDepth[probe]) { hi = mid; pixel = probe; }
                else lo = mid;
            }
            float3 surface = ReconstructScreenPosition(pixel, opaqueDepth[pixel], extent, globalParams.inverseViewProj);
            if (length(surface - (origin + hi * direction)) < max(4.0f * stepSize, hi * 0.02f))
                return opaqueDiffuse[pixel].rgb + opaqueSpecular[pixel].rgb;
            break;
        }
        previous = t;
        t = t * 1.19f + stepSize;
    }
    return Environment(direction, roughness, env);
}

struct Output
{
    float4 diffuse : SV_Target0;
    float4 specular : SV_Target1;
    uint instance : SV_Target2;
};

[shader("fragment")]
Output main(V2F input)
{
    GSMaterial m = GSLoad<GSMaterial>(materials, globalParams.materials.offset + input.materialIndex);
    float4 base = m.baseColorFactor;
    if (m.baseColorTexture != ~0u) base *= MaterialTexture(m.baseColorTexture, input.uv);
    if (base.a < RasterAlphaThreshold(uint2(input.pos.xy))) discard;
    if ((globalParams.dbgMaterialFlags & uint(MaterialFlagsBits.DbgWhiteBaseColor)) != 0) base.rgb = 1;
    float2 rm = float2(m.roughnessFactor, m.metallicFactor);
    if (m.metallicRoughnessTexture != ~0u) rm *= MaterialTexture(m.metallicRoughnessTexture, input.uv).gb;
    float tr = m.transmissionFactor * (1.0f - saturate(rm.y));
    if (m.transmissionTexture != ~0u) tr *= MaterialTexture(m.transmissionTexture, input.uv).r;
    if (tr <= 0) discard;

    float3 p = ReconstructScreenPosition(uint2(input.pos.xy), input.pos.z, float2(globalParams.fbWidth, globalParams.fbHeight), globalParams.inverseViewProj);
    float3 v = SurfaceToCamera(globalParams, p);
    float3 n = normalize(input.normal);
    if (m.normalTexture != ~0u)
    {
        float2 xy = (MaterialTexture(m.normalTexture, input.uv).rg * 2 - 1) * m.normalScale;
        n = normalize(input.tangent * xy.x + input.bitangent * xy.y + n * sqrt(saturate(1 - dot(xy, xy))));
    }
    float ior = max(1.0f, m.ior);
    if (dot(n, v) < 0) { n = -n; ior = rcp(ior); }
    float f = FrDielectric(saturate(dot(n, v)), ior);
    float3 reflected = reflect(-v, n);
    GSLight env = GSLoad<GSLight>(lights, globalParams.lights.offset);
    float3 reflection = TraceOpaqueScreen(p, reflected, rm.x, env);
    float3 spec = lerp(float3(f), base.rgb, rm.y) * reflection;
    if (f < 1.0f)
        spec += (1.0f - f) * tr * base.rgb * TraceOpaqueScreen(p, refract(-v, n, rcp(ior)), rm.x, env);

    float3 emit = m.emissiveFactor;
    if (m.emissiveTexture != ~0u) emit *= MaterialTexture(m.emissiveTexture, input.uv).rgb;
    float diffuseWeight = saturate(1.0f - rm.y - tr) * (1.0f - f);
    float3 irradiance = 0;
    if (diffuseWeight > 0)
    {
        irradiance = env.color * env.power;
        if (globalParams.hasEnvMap != 0 && GSLightHasFlag(env, uint(GSLightFlagsBits.EnvironmentMap)))
            irradiance *= SHIrradiance(globalParams.envSHCoeffs, n, radians(env.params.x));
        for (uint i = 1; i < globalParams.lights.count; i++)
        {
            GSLight light = GSLoad<GSLight>(lights, globalParams.lights.offset + i);
            LightLiSample s = SampleAnalyticLight(light, LightSampleContext(p, n), float2(0.5f));
            if (s.pdf > 0) irradiance += s.Li * (saturate(dot(n, s.wi)) / (Pi * s.pdf));
        }
    }
    return {float4(emit + base.rgb * diffuseWeight * irradiance, 1), float4(spec, 1), input.instanceID - globalParams.instances.offset};
}
