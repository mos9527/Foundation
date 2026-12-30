#include "IRasterScreenLighting.slang"
#include "RasterColor.h"

#ifdef RASTER_SCALED
[[SpecializationConstant]] uint upsampling;
static const uint packDirect = 0;

// Use the same sample centers as the bilateral gather, including the lower-pixel
// tie break at exact half and quarter resolution.
float2 BilinearSignalUV(uint2 pixel, uint2 extent, uint2 size)
{
    if (all(extent == size * 4u) || all(extent == size * 2u))
        return (float2(pixel) + 1.0f) / float2(extent);
    uint2 lo, hi, p0, p1;
    float2 f;
    RasterFilterFootprint(pixel, extent, size, lo, hi, p0, p1, f);
    return (float2(lo) + f + 0.5f) / float2(size);
}
#elif !defined(RASTER_DIRECT_COMPOSE)
[[SpecializationConstant]] uint packDirect = 0;
#endif
#ifdef RASTER_DIRECT_COMPOSE
#include "IRasterDirectUpsample.slang"
#else
Texture2D<float4> diffuseSignal;
Texture2D<float4> specularSignal;
Texture2D<float4> environmentSpecular;
#endif
RWTexture2D<float4> outputDiffuse;
RWTexture2D<float4> outputSpecular;
#ifdef RASTER_SCENE_COLOR
RWTexture2D<float4> sceneColor;
#endif

[shader("compute")]
#if defined(RASTER_SCALED) || defined(RASTER_DIRECT_COMPOSE)
[numthreads(16, 8, 1)]
#else
[numthreads(8, 8, 1)]
#endif
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    if (any(pixel >= extent))
        return;
    int3 tap = int3(pixel, 0);
    float z = depth.Load(tap);
    float3 diffuse = pc.baseIsEmissive && z <= EPS ? 0 : baseDiffuse.Load(tap).rgb;
    float3 specular = baseSpecular.Load(tap).rgb;
    float4 packed = RT1.Load(tap);
    if (z > EPS && !RasterUnlit(packed))
    {
        float4 material = RT0.Load(tap);
        float3 n = unpackUnitOctahedralSnorm(packed.xy * 2 - 1);
        float3 p = ReconstructScreenPosition(pixel, z, float2(extent), globalParams.inverseViewProj);
        float3 v = SurfaceToCamera(globalParams, p);
        float3 albedo = ScreenDiffuseAlbedo(material, packed);
        if (pc.directMode != 0 && !BaseIncludesAmbient())
            diffuse += albedo * RasterDiffuseAmbient(pixel, n);
#ifdef RASTER_DIRECT_COMPOSE
        uint2 grid;
        sampledDirectDiffuse.GetDimensions(grid.x, grid.y);
        float4 d, s;
        UpsampleDirect(sampledDirectDiffuse, sampledDirectSpecular, pixel, extent, grid, material, packed, n, v, d, s);
        diffuse += d.rgb;
        specular += s.rgb;
#else
        float viewZ = -mul(globalParams.view, float4(p, 1)).z;
        bool usable = viewZ > 0 && viewZ < kPTDenoisingRange && dot(n, v) > 0;
        // DIRECT has already applied the material response when a screen hit or debug view reads it.
        if (pc.directMode == kRasterDirectReconstructed)
        {
            diffuse += sampledDirectDiffuse[pixel].rgb;
            specular += sampledDirectSpecular[pixel].rgb;
            usable = usable && (pc.diffuseEnabled || pc.specularEnabled);
        }
        float4 diff = 0, spec = 0;
#ifdef RASTER_SCALED
        if (usable && upsampling == kRasterUpsampleBilinear)
        {
            uint2 size;
            diffuseSignal.GetDimensions(size.x, size.y);
            float2 uv = BilinearSignalUV(pixel, extent, size);
            // The LUT sampler is linear with clamp-to-edge addressing.
            diff = diffuseSignal.SampleLevel(gLutSampler, uv, 0);
            spec = specularSignal.SampleLevel(gLutSampler, uv, 0);
        }
        else if (usable)
            usable = UpsampleSignals(diffuseSignal, specularSignal, pixel, viewZ, n, material.a,
                                     pc.specularEnabled != 0, diff, spec, upsampling == kRasterUpsampleDirectBilateral);
#else
        diff = diffuseSignal.Load(tap);
        spec = specularSignal.Load(tap);
        if (packDirect)
        {
            // The standalone resolve tests Hi-Z, independently of compose's view-space fallback.
            float traceZ = screenHiZ[pixel];
            if (traceZ > 0 && traceZ < kPTDenoisingRange)
                diff = PackSignal(diff);
            else
                diff = spec = 0;
        }
#endif
        if (usable)
        {
            float3 F0 = lerp(float3(F0FromIor(1.5f)), material.rgb, packed.z);
            if (pc.directMode == kRasterDirectRaw || pc.diffuseEnabled != 0)
                diffuse += diff.rgb * albedo;
            if (pc.diffuseEnabled != 0)
                diffuse -= pc.diffuse.strength * albedo * RasterDiffuseAmbient(pixel, n);
            bool glossy = pc.specularEnabled != 0 && ReflectionBlend(material.a) > 0;
            if ((globalParams.dbgMaterialFlags & uint(MaterialFlagsBits.DbgDiffuseOnly)) == 0)
            {
                if (pc.directMode == kRasterDirectRaw || glossy)
                {
                    float3 factor = SpecularMaterialFactor(n, v, F0, material.a);
                    // Keep the demodulated signal's finite check, range and FP16 quantization.
                    if (packDirect)
                        spec.rgb = TruncateFP16(PackSignal(float4(spec.rgb / factor, 0)).rgb);
                    specular += spec.rgb * factor;
                }
                if (glossy)
                    specular -= ReflectionBlend(material.a) * environmentSpecular.Load(tap).rgb;
            }
        }
        else if (pc.directMode == kRasterDirectRaw)
        {
            uint2 directTap;
            if (DirectTap(pixel, sampledDirectDiffuse, directTap))
            {
                diffuse += albedo * sampledDirectDiffuse[directTap].rgb;
                specular += sampledDirectSpecular[directTap].rgb;
            }
        }
#endif
    }
    float3 limit = globalParams.rasterPackedHDR ? kPackedHDRMax : float3(kScreenRadianceMax);
    diffuse = clamp(diffuse, 0, limit);
    specular = clamp(specular, 0, limit);
#ifdef RASTER_FOG
    float4 fog = FogAtDepth(compose.grid, FroxelUV(pixel + .5f), FroxelViewDepth(z));
    diffuse = LimitRasterColor(fog.rgb + fog.a * StoredRadiance(diffuse, globalParams.rasterPackedHDR),
                               globalParams.rasterPackedHDR);
    specular = fog.a * StoredRadiance(specular, globalParams.rasterPackedHDR);
#endif
#ifdef RASTER_SCENE_COLOR
    diffuse = StoredRadiance(diffuse, globalParams.rasterPackedHDR);
    specular = StoredRadiance(specular, globalParams.rasterPackedHDR);
    sceneColor[pixel] = float4(min(diffuse + specular, limit), 1);
#endif
    outputDiffuse[pixel] = float4(diffuse, 1);
    outputSpecular[pixel] = float4(specular, 1);
}
