import ICommon;
import IFlags;
import IPostprocess;
public Texture3D<float4> gTextures3D[];
SamplerState lutSampler;
uniform UBO globalParams;
Texture2D<float> depth;
Texture2D<float4> diffuse;
Texture2D<float4> specular;
Texture2D<float4> processedColor, processedSpecular, bloom;
Texture2D<uint> ids;
struct Display {
    float4 outline; float4 grid;
    uint selected; uint diagnostic; uint lut; uint linearOutput;
    uint colorSource; float bloomIntensity; UberSettings settings;
};
[[vk::push_constant]] Display pc;

[shader("fragment")]
float4 fragMain(float2 uv : TEXCOORD0) : SV_Target
{
    uint w, h;
    ids.GetDimensions(w, h);
    int2 hi = int2(w, h) - 1;
    int2 p = clamp(int2(uv * float2(w, h)), 0, hi);
    uint mode = pc.diagnostic;
    float3 rgb;
    if (mode == 0)
    {
        if (pc.colorSource == 2) rgb = processedColor[p].rgb;
        else if (pc.colorSource == 1) rgb = processedColor[p].rgb + processedSpecular[p].rgb;
        else rgb = diffuse[p].rgb + specular[p].rgb;
        if (pc.bloomIntensity > 0)
            rgb += pc.bloomIntensity * bloom.SampleLevel(lutSampler, uv, 0).rgb;
    }
    else if (mode == uint(ViewFlagsBits.AOVSpecular)) rgb = specular[p].rgb;
    else if (mode == uint(ViewFlagsBits.AOVSampleCount))
    {
        float ratio = saturate(diffuse[p].a / max(1.0, float(globalParams.accumulatedFrames + globalParams.ptSamplesPerPixel)));
        rgb = saturate(float3(2 * ratio - 1, 1 - abs(2 * ratio - 1), 1 - 2 * ratio));
    }
    else rgb = diffuse[p].rgb;
    if (pc.linearOutput != 0) return float4(rgb, 1);
    if (mode == 0)
        rgb = UberPostprocess(rgb, uv, pc.settings, gTextures3D[NonUniformResourceIndex(pc.lut)], lutSampler);
    else if (mode == uint(ViewFlagsBits.AOVDiffuse) || mode == uint(ViewFlagsBits.AOVSpecular) || mode == uint(ViewFlagsBits.SHARCRadiance))
    {
        PostprocessInfo pp; pp.Exposure = globalParams.camEV;
        rgb = Postprocess(rgb, pp, gTextures3D[NonUniformResourceIndex(pc.lut)], lutSampler);
    }
    if (pc.grid.a > 0.0 && IsMatrixProjection(globalParams.cameraProjection))
    {
        float2 ndc = float2(uv.x * 2 - 1, 1 - uv.y * 2);
        float4 nearPoint = mul(globalParams.inverseViewProj, float4(ndc, 1, 1));
        float3 origin = nearPoint.xyz / nearPoint.w;
        float3 ray = -SurfaceToCamera(globalParams, origin);
        float t = -origin.y / (abs(ray.y) < 1e-7 ? 1e-7 : ray.y);
        float3 world = origin + ray * t;
        float2 cell = world.xz * 2.0;
        float2 footprint = max(fwidth(cell), 1e-4);
        float2 edge = abs(frac(cell + .5) - .5) / footprint;
        float line = saturate(1.0 - min(edge.x, edge.y));
        float fade = saturate(1.0 - max(footprint.x, footprint.y) * 2.0);
        float4 clip = mul(globalParams.proj, mul(globalParams.view, float4(world, 1)));
        if (abs(ray.y) >= 1e-7 && t >= 0 && clip.z / clip.w >= depth[p])
            rgb = lerp(rgb, pc.grid.rgb, line * fade * pc.grid.a);
    }
    if (pc.selected != ~0u && ids[p] != pc.selected &&
        (ids[max(p - int2(1,0), 0)] == pc.selected || ids[min(p + int2(1,0), hi)] == pc.selected ||
         ids[max(p - int2(0,1), 0)] == pc.selected || ids[min(p + int2(0,1), hi)] == pc.selected))
        rgb = lerp(rgb, pc.outline.rgb, pc.outline.a);
    return float4(rgb, 1);
}
