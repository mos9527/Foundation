#include "IRasterScreenLighting.slang"

Texture2D<float4> diffuseSignal;
Texture2D<float4> specularSignal;
Texture2D<float4> environmentSpecular;
RWTexture2D<float4> outputDiffuse;
RWTexture2D<float4> outputSpecular;

#ifdef RASTER_SCALED
// Match the full-resolution surface before restoring its material response. If none of
// the four traced locations represents this surface, preserve its original lighting.
bool UpsampleSignals(uint2 pixel, float z, float3 n, float roughness, out float3 diffuse, out float3 specular)
{
    uint2 size;
    diffuseSignal.GetDimensions(size.x, size.y);
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    // Invert the center mapping. Fractional scales alternate between adjacent pixel spacings.
    uint2 count = (2u * (pixel + 1u) * size + extent) / (2u * extent);
    uint2 lo = max(count, 1u) - 1u, hi = min(count, size - 1u);
    uint2 p0 = RasterSamplePixel(lo, extent, size), p1 = RasterSamplePixel(hi, extent, size);
    float2 f = saturate((float2(pixel) - float2(p0)) / float2(max(p1 - p0, 1u)));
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
        if (w == 0 || instanceID[source] != instance)
            continue;
        float tapZ = screenHiZ[source];
        if (tapZ >= kPTDenoisingRange || abs(tapZ - z) > 0.1f * z)
            continue;
        float3 tapN = unpackUnitOctahedralSnorm(RT1[source].xy * 2 - 1);
        float tapRoughness = RT0[source].a;
        if (pc.specularEnabled != 0 && glossy != (ReflectionBlend(tapRoughness) > 0))
            continue;
        w *= pow(saturate(dot(n, tapN)), 8.0f) / (1 + 64 * abs(tapZ - z) / max(z, EPS));
        diffuse += w * diffuseSignal[tap].rgb;
        specular += w * specularSignal[tap].rgb;
        total += w;
    }
    diffuse /= max(total, 1e-6f);
    specular /= max(total, 1e-6f);
    return total > 1e-6f;
}
#endif

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    if (any(pixel >= extent))
        return;
    int3 tap = int3(pixel, 0);
    float3 diffuse = baseDiffuse.Load(tap).rgb;
    float3 specular = baseSpecular.Load(tap).rgb;
    float z = depth.Load(tap);
    if (z > EPS)
    {
        float4 material = RT0.Load(tap);
        float4 packed = RT1.Load(tap);
        float3 n = unpackUnitOctahedralSnorm(packed.xy * 2 - 1);
        float3 p = ReconstructScreenPosition(pixel, z, float2(extent), globalParams.inverseViewProj);
        float3 v = SurfaceToCamera(globalParams, p);
        float viewZ = -mul(globalParams.view, float4(p, 1)).z;
        bool usable = viewZ > 0 && viewZ < kPTDenoisingRange && dot(n, v) > 0;
        float3 albedo = ScreenDiffuseAlbedo(material, packed);
        if (pc.directEnabled != 0)
            diffuse += albedo * RasterDiffuseAmbient(pixel, n);
        float3 diff = 0, spec = 0;
#ifdef RASTER_SCALED
        if (usable)
            usable = UpsampleSignals(pixel, viewZ, n, material.a, diff, spec);
#else
        diff = diffuseSignal.Load(tap).rgb;
        spec = specularSignal.Load(tap).rgb;
#endif
        if (usable)
        {
            float3 F0 = lerp(float3(F0FromIor(1.5f)), material.rgb, packed.z);
            if (pc.directEnabled != 0 || pc.diffuseEnabled != 0)
                diffuse += diff * albedo;
            if (pc.diffuseEnabled != 0)
                diffuse -= pc.diffuse.strength * albedo * RasterDiffuseAmbient(pixel, n);
            bool glossy = pc.specularEnabled != 0 && ReflectionBlend(material.a) > 0;
            if ((globalParams.dbgMaterialFlags & uint(MaterialFlagsBits.DbgDiffuseOnly)) == 0)
            {
                if (pc.directEnabled != 0 || glossy)
                    specular += spec * SpecularMaterialFactor(n, v, F0, material.a);
                if (glossy)
                    specular -= ReflectionBlend(material.a) * environmentSpecular.Load(tap).rgb;
            }
        }
        else if (pc.directEnabled != 0)
        {
            uint2 directTap = pixel;
#ifdef RASTER_SCALED
            if (DirectTap(pixel, sampledDirectDiffuse, directTap))
#endif
            {
                diffuse += sampledDirectDiffuse[directTap].rgb;
                specular += sampledDirectSpecular[directTap].rgb;
            }
        }
    }
    outputDiffuse[pixel] = float4(clamp(diffuse, 0, kScreenRadianceMax), 1);
    outputSpecular[pixel] = float4(clamp(specular, 0, kScreenRadianceMax), 1);
}
