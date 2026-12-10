#include "IRasterScreenLighting.slang"

Texture2D<float4> diffuseSignal;
Texture2D<float4> specularSignal;
Texture2D<float4> environmentSpecular;
RWTexture2D<float4> outputDiffuse;
RWTexture2D<float4> outputSpecular;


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
        float4 diff = 0, spec = 0;
#ifdef RASTER_SCALED
        if (usable)
            usable = UpsampleSignals(diffuseSignal, specularSignal, pixel, viewZ, n, material.a,
                                     pc.specularEnabled != 0, diff, spec);
#else
        diff = diffuseSignal.Load(tap);
        spec = specularSignal.Load(tap);
#endif
        if (usable)
        {
            float3 F0 = lerp(float3(F0FromIor(1.5f)), material.rgb, packed.z);
            if (pc.directEnabled != 0 || pc.diffuseEnabled != 0)
                diffuse += diff.rgb * albedo;
            if (pc.diffuseEnabled != 0)
                diffuse -= pc.diffuse.strength * albedo * RasterDiffuseAmbient(pixel, n);
            bool glossy = pc.specularEnabled != 0 && ReflectionBlend(material.a) > 0;
            if ((globalParams.dbgMaterialFlags & uint(MaterialFlagsBits.DbgDiffuseOnly)) == 0)
            {
                if (pc.directEnabled != 0 || glossy)
                    specular += spec.rgb * SpecularMaterialFactor(n, v, F0, material.a);
                if (glossy)
                    specular -= ReflectionBlend(material.a) * environmentSpecular.Load(tap).rgb;
            }
        }
        else if (pc.directEnabled != 0)
        {
            uint2 directTap;
            if (DirectTap(pixel, sampledDirectDiffuse, directTap))
            {
                diffuse += sampledDirectDiffuse[directTap].rgb;
                specular += sampledDirectSpecular[directTap].rgb;
            }
        }
    }
    outputDiffuse[pixel] = float4(clamp(diffuse, 0, kScreenRadianceMax), 1);
    outputSpecular[pixel] = float4(clamp(specular, 0, kScreenRadianceMax), 1);
}
