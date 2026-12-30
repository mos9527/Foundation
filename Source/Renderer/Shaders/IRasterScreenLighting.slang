import ICommon;
import IFlags;
import IMath;
import IBxDF;
import IRasterScreenIndirect;
import IRasterMaterial;
import IScreenSpace;
import ITables;

#ifdef RASTER_FOG
#include "IFroxelGrid.slang"
#include "IFroxelFog.slang"
struct ScreenFogPush
{
    RasterScreenSettings settings;
    FroxelGrid grid;
};
[[vk::push_constant]] ScreenFogPush compose;
property pc: RasterScreenSettings { get { return compose.settings; } }
#else
[[vk::push_constant]] RasterScreenSettings pc;
#endif
Texture2D<float4> baseSpecular;
Texture2D<float4> sampledDirectDiffuse;
Texture2D<float4> sampledDirectSpecular;

#include "IRasterDirectFactor.slang"

float4 PackSignal(float4 signal)
{
    float3 rgb = all(isfinite(signal.rgb)) ? signal.rgb : float3(0);
    return clamp(float4(rgb, isfinite(signal.a) ? signal.a : 0), 0, kScreenRadianceMax);
}

float ReflectionBlend(float roughness)
{
    return pc.specularStrength * (1 - smoothstep(max(pc.maxRoughness - 0.1f, 0), pc.maxRoughness, roughness));
}

bool SampleGlossy(uint2 pixel, float3 n, float3 v, float roughness, float3 F0,
                  out float3 direction, out float3 throughput)
{
    quat toLocal = quatRotateToZ(n);
    float3 wo = toLocal.rotate(v);
    PCG rng = PCG(pixel, globalParams.frameNumber, 1u);
    float alpha = max(roughness * roughness, 1e-5f);
    TrowbridgeReitzDistribution ggx = TrowbridgeReitzDistribution(alpha, alpha);
    float3 wm = ggx.EffectivelySmooth() ? float3(0, 0, 1) : ggx.Sample_wm(wo, rng.sample2D());
    float3 wi = reflect(-wo, wm);
    if (wi.z <= 0)
        return false;

    direction = toLocal.conjugate().rotate(wi);
    // Visible-normal GGX sampling gives f * cos / pdf = F * G2 / G1(wo).
    throughput = SchlickFresnel(F0, float3(1), saturate(dot(wo, wm))) * ggx.G(wo, wi) / ggx.G1(wo);
    return true;
}

// Gather the lower-resolution signal at a full-resolution G-buffer surface.
bool UpsampleSignals(Texture2D<float4> diffuseSignal, Texture2D<float4> specularSignal,
                     uint2 pixel, float z, float3 n, float roughness, bool matchGlossy,
                     out float4 diffuse, out float4 specular, bool packedDirect = false)
{
    uint2 size;
    diffuseSignal.GetDimensions(size.x, size.y);
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    uint2 lo, hi, p0, p1;
    float2 f;
    // At exactly 25% the sample centers are 4*i+1. Rounded extents need the general mapping.
    if (packedDirect && all(extent == size * 4u))
    {
        uint2 count = (pixel + 3u) >> 2;
        lo = max(count, 1u) - 1u;
        hi = min(count, size - 1u);
        p0 = 4u * lo + 1u;
        p1 = 4u * hi + 1u;
        f = saturate((float2(pixel) - float2(p0)) / float2(max(p1 - p0, 1u)));
    }
    else
        RasterFilterFootprint(pixel, extent, size, lo, hi, p0, p1, f);
    uint instance = instanceID[pixel];
    bool glossy = ReflectionBlend(roughness) > 0;
    float total = 0;
    diffuse = specular = 0;
    [unroll] for (uint y = 0; y < 2; ++y)
    [unroll] for (uint x = 0; x < 2; ++x)
    {
        float w = (x ? f.x : 1 - f.x) * (y ? f.y : 1 - f.y);
        uint2 tap = uint2(x ? hi.x : lo.x, y ? hi.y : lo.y);
        uint2 source = uint2(x ? p1.x : p0.x, y ? p1.y : p0.y);
        float tapZ;
        if (packedDirect)
        {
            // PackSignal guarantees finite values. Zero rejected weights so all four
            // taps can be fetched without divergent early exits.
            tapZ = screenHiZ[source];
            bool valid = instanceID[source] == instance && tapZ < kPTDenoisingRange && abs(tapZ - z) <= 0.1f * z;
            w = valid ? w : 0;
        }
        else
        {
            if (w == 0 || instanceID[source] != instance)
                continue;
            tapZ = screenHiZ[source];
            if (tapZ >= kPTDenoisingRange || abs(tapZ - z) > 0.1f * z)
                continue;
            if (matchGlossy && glossy != (ReflectionBlend(RT0[source].a) > 0))
                continue;
        }
        float3 tapN = unpackUnitOctahedralSnorm(RT1[source].xy * 2 - 1);
        w *= pow(saturate(dot(n, tapN)), 8.0f) / (1 + 64 * abs(tapZ - z) / max(z, EPS));
        diffuse += w * diffuseSignal[tap];
        specular += w * specularSignal[tap];
        total += w;
    }
    if (total <= 1e-6f)
    {
        diffuse = specular = 0;
        return false;
    }
    diffuse /= total;
    specular /= total;
    return true;
}
