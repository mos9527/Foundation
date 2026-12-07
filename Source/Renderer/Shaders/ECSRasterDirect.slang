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
import ITables;
uniform UBO globalParams;
ByteAddressBuffer lights;
Texture2D<float4> RT0;
Texture2D<float4> RT1;
Texture2D<float> depth;
RWTexture2D<float4> diffuseOutput;
RWTexture2D<float4> specularOutput;
RaytracingAccelerationStructure scene;
ByteAddressBuffer instances;
ByteAddressBuffer materials;
ByteAddressBuffer staticPrimitives;
ByteAddressBuffer dynamicPrimitives;
SamplerState materialSampler;

#define RASTER_RT_SHADOWS 1
#include "IRasterLights.slang"
#include "IRasterGrid.slang"

[shader("compute")]
[numthreads(kTileWidth, kTileWidth, 1)]
void main(uint2 tap : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex)
{
    uint2 size;
    diffuseOutput.GetDimensions(size.x, size.y);
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    uint2 pixel = RasterSamplePixel(min(tap, size - 1u), extent, size);
    bool valid = all(tap < size);
    float z = valid ? depth[pixel] : 0;
    float3 p = z > EPS ? ReconstructScreenPosition(pixel, z, float2(extent), globalParams.inverseViewProj) : 0;
    // Partial tiles must participate in every group barrier.
    CullLights(groupIndex, z > EPS, p);
    if (!valid) return;
    if (z <= EPS)
    {
        diffuseOutput[tap] = 0;
        specularOutput[tap] = 0;
        return;
    }
    float4 material = RT0[pixel], packed = RT1[pixel];
    float3 n = unpackUnitOctahedralSnorm(packed.xy * 2 - 1);
    bool diffuseOnly = (globalParams.dbgMaterialFlags & uint(MaterialFlagsBits.DbgDiffuseOnly)) != 0;
    DirectLighting light = EvaluateDirect(pixel, p, n, SurfaceToCamera(globalParams, p),
                                          material.rgb, packed.z, material.a, diffuseOnly);
    diffuseOutput[tap] = float4(clamp(light.diffuse, 0, 65504), light.distance);
    specularOutput[tap] = float4(clamp(light.specular, 0, 65504), light.visibility);
}
