import ICommon;
import IMath;
import IRTScreenIndirect;
import IScreenSpace;

[[vk::push_constant]] RasterDiffuseSettings settings;
RWTexture2D<float4> outputDiffuse;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    if (any(pixel >= extent))
        return;
    int3 tap = int3(pixel, 0);
    float3 diffuse = baseDiffuse.Load(tap).rgb;
    float z = depth.Load(tap);
    if (z > EPS)
    {
        float4 packed = RT1.Load(tap);
        float3 albedo = ScreenDiffuseAlbedo(RT0.Load(tap), packed);
        float3 n = unpackUnitOctahedralSnorm(packed.xy * 2 - 1);
        float3 p = ReconstructScreenPosition(pixel, z, float2(extent), globalParams.inverseViewProj);
        if (any(albedo > EPS) && dot(n, SurfaceToCamera(globalParams, p)) > 0)
        {
            float3 ambient = RasterDiffuseAmbient(pixel, n);
            float3 incident = TraceDiffuse(settings, pixel, p, n, ambient, baseDiffuse, false).rgb;
            diffuse = ComposeDiffuse(settings.strength, diffuse, albedo, incident, ambient);
        }
    }
    outputDiffuse[pixel] = float4(clamp(diffuse, 0, kScreenRadianceMax), 1);
}
