import ICommon;
import IFlags;
import IPTCamera;
#include "ViewParams.h"
#include "DisplayColor.h"
import IMath;
SamplerState displaySampler;
uniform UBO globalParams;
Texture2D<float> depth;
#ifdef EDITOR_MATCAP
Texture2D<float4> normalMetallic, baseColorRoughness;
Texture2D<float4> matcaps[];
#else
public Texture3D<float4> gTextures3D[];
Texture2D<float4> diffuse;
Texture2D<float4> specular;
Texture2D<float4> processedColor, processedSpecular, bloom;
StructuredBuffer<uint2> neeCurrent, neePrevious;
#endif
Texture2D<uint> ids;
[[vk::push_constant]] DisplayPush pc;

float GridCoverage(float2 uv, int2 pixel, int2 hi)
{
    // Intersect the unjittered display ray with Y = 0. Its view-space Z direction is -1.
    bool ortho = globalParams.cameraProjection == uint32_t(CameraProjection::Orthographic);
    float2 ndc = float2(uv.x * 2 - 1, 1 - uv.y * 2);
    float3 offset = mul(globalParams.inverseView, float4(ndc * globalParams.cameraTanHalfFov, 0, 0)).xyz;
    float3 origin = globalParams.camPosition.xyz + (ortho ? offset : 0);
    float3 ray = globalParams.camDirection.xyz + (ortho ? 0 : offset);
    float viewZ = -origin.y / (abs(ray.y) < 1e-7 ? 1e-7 : ray.y);
    float2 cell = (origin.xz + ray.xz * viewZ) * 2.0;
    float2 footprint = max(fwidth(cell), 1e-4);
    float2 edge = abs(frac(cell + .5) - .5) / footprint;
    float line = saturate(1.0 - min(edge.x, edge.y));
    float fade = saturate(1.0 - max(footprint.x, footprint.y) * 2.0);
    float gridDepth = ortho ? globalParams.proj[2][3] - viewZ * globalParams.proj[2][2]
                            : (origin.y != 0 ? -globalParams.zNear * ray.y / origin.y : 0);
    float2 depthSlope = float2(ddx(gridDepth), ddy(gridDepth));
    if (abs(ray.y) < 1e-7 || viewZ < globalParams.zNear || gridDepth < 0 || line * fade == 0)
        return 0;

    // Allow for floating-point depth and subpixel rasterization of coplanar triangles.
    float bias = abs(gridDepth) * 1e-6 + dot(abs(depthSlope), float2(1.0 / 256.0));
    if (all(globalParams.rasterJitterNDC == 0))
        return gridDepth + bias >= depth[pixel] ? line * fade : 0;

    // Compare the plane at each jittered depth sample before filtering visibility at silhouettes.
    float2 pixelsPerNDC = float2(hi + 1) * float2(.5, -.5);
    float2 rasterPixel = float2(pixel) + globalParams.rasterJitterNDC * pixelsPerNDC;
    int2 base = int2(floor(rasterPixel));
    float2 f = frac(rasterPixel);
    float visibility = 0;
    for (int y = 0; y < 2; ++y)
    for (int x = 0; x < 2; ++x)
    {
        int2 tap = clamp(base + int2(x, y), 0, hi);
        float tapDepth = gridDepth + dot(depthSlope, float2(tap) - rasterPixel);
        float weight = (x == 0 ? 1 - f.x : f.x) * (y == 0 ? 1 - f.y : f.y);
        visibility += weight * float(tapDepth + bias >= depth[tap]);
    }
    return line * fade * visibility;
}

float3 EncodeDebug(float3 rgb)
{
    TonemapInfo info;
    SrgbEOTF srgb;
    return DisplaySRGB(pc.encodeDebugSrgb != 0 ? srgb.Inverse(info, rgb) : rgb);
}

bool IsSelected(uint instance)
{
    uint word = instance >> 5;
    if (word >= pc.selectionWordCount)
        return false;
    return (Ptr<uint, Access.Read, AddressSpace.Device>(pc.selectionAddress)[word] & (1u << (instance & 31))) != 0;
}

#ifndef EDITOR_MATCAP
uint2 UnpackExtent()
{
    return uint2(pc.packedExtent & 0xffffu, pc.packedExtent >> 16);
}

float3 SampleSceneColor(float2 uv)
{
    float3 rgb;
    if (pc.colorSource == 2) rgb = processedColor.SampleLevel(displaySampler, uv, 0).rgb;
    else if (pc.colorSource == 1)
        rgb = processedColor.SampleLevel(displaySampler, uv, 0).rgb + processedSpecular.SampleLevel(displaySampler, uv, 0).rgb;
    else
        rgb = diffuse.SampleLevel(displaySampler, uv, 0).rgb + specular.SampleLevel(displaySampler, uv, 0).rgb;
    if (pc.bloomIntensity > 0)
        rgb += pc.bloomIntensity * bloom.SampleLevel(displaySampler, uv, 0).rgb;
    return rgb;
}
#include "DisplayResolve.h"

float3 GuideRamp(float t)
{
    float3 blue = float3(.025, .095, .66), cyan = float3(0, .63, .55), yellow = float3(1, .86, .06);
    return t < .5 ? lerp(blue, cyan, 2 * t) : lerp(cyan, yellow, 2 * t - 1);
}

// Inspect the newly trained distribution, before next frame's reprojection.
// Read the actual feedback records, including on a paused progressive frame.
float3 ShowFeedback(float2 uv)
{
    uint2 extent = UnpackExtent();
    uint2 pixel = uint2(uv * extent);
    if (any(pixel >= extent)) return 0;
    uint2 shift = pc.diagnostic != 0 ? neePrevious[0] : neeCurrent[0];
    uint2 tile = (pixel + shift) / 8;
    uint base = 1 + (tile.y * ((extent.x + 14) / 8) + tile.x) * 8;
    uint2 entries[8];
    uint count = 0;
    float total = 0;
    [unroll] for (uint i = 0; i < 8; ++i)
    {
        entries[i] = pc.diagnostic != 0 ? neePrevious[base + i] : neeCurrent[base + i];
        float weight = asfloat(entries[i].y);
        if (weight > 0) ++count;
        total += weight;
    }
    if (!count) return 0;
    bool usable = count >= clamp(globalParams.neeATMinSamples, 1u, 8u);
    if (pc.colorSource == EDITOR_NEE_COVERAGE)
        return usable ? GuideRamp(float(count - 1) / 7) : float3(.95, .04, .02);
    if (!usable) return 0;

    // Repeated IDs contribute their combined mass to the proposal.
    uint best = ~0u;
    float peak = 0;
    [unroll] for (uint i = 0; i < 8; ++i)
    {
        uint id = entries[i].x;
        float sum = 0;
        [unroll] for (uint j = 0; j < 8; ++j)
            if (entries[j].x == id) sum += asfloat(entries[j].y);
        if (sum > peak || (sum == peak && id < best))
        {
            best = id;
            peak = sum;
        }
    }
    if (pc.colorSource == EDITOR_NEE_SHARE) return GuideRamp(saturate(peak / total));
    uint hash = best * 0x9e3779b9u + 0x7f4a7c15u;
    hash = (hash ^ (hash >> 16)) * 0x85ebca6bu;
    float hue = float(hash >> 8) * (1.0f / 16777216.0f);
    return .04 + .92 * saturate(abs(frac(hue + float3(0, 2.0/3, 1.0/3)) * 6 - 3) - 1);
}
#endif

[shader("fragment")]
float4 fragMain(float2 displayUV : TEXCOORD0) : SV_Target
{
    // Resample scene-linear color and bloom together, before the display transform.
    // Keep screen effects such as vignette in the final lens frame.
    float2 displayPixel = fwidth(displayUV);
    float2 uv;
    if (!DisplayToRenderUV(globalParams, displayUV, uv))
        return float4(0, 0, 0, 1);
    uint w, h;
    ids.GetDimensions(w, h);
    int2 hi = int2(w, h) - 1;
    int2 p = clamp(int2(uv * float2(w, h)), 0, hi);
#ifdef EDITOR_MATCAP
    float3 rgb = 0;
    if (depth[p] > EPS)
    {
        float3 normalWS = unpackUnitOctahedralSnorm(normalMetallic[p].xy * 2 - 1);
        float3 normalVS = normalize(mul((float3x3)globalParams.view, normalWS));
        float2 matcapUV = float2(normalVS.x, -normalVS.y) * 0.496 + 0.5;
        rgb = matcaps[NonUniformResourceIndex(pc.displayTexture)].SampleLevel(displaySampler, matcapUV, 0).rgb
            * baseColorRoughness[p].rgb;
    }
    rgb = EncodeDebug(rgb * pc.matcapBrightness);
#else
    uint mode = pc.diagnostic;
    float3 rgb;
    bool guideView = pc.colorSource >= EDITOR_NEE_COVERAGE && pc.colorSource <= EDITOR_NEE_SHARE;
    bool denoiser = pc.colorSource == EDITOR_DENOISER;
    if (denoiser)
        rgb = diffuse[p].rgb;
    else if (guideView)
        rgb = ShowFeedback(uv);
    else if (pc.colorSource == EDITOR_PROBES)
        rgb = diffuse[p].rgb;
    else if (pc.colorSource == EDITOR_NO_TRACE)
        rgb = 0;
    else if (pc.colorSource == EDITOR_MOTION)
    {
        // Unjittered previous-minus-current displacement, in render pixels. Hue gives
        // direction (+X red, +Y down); black is stationary and brightness shows speed.
        float2 motion = diffuse[p].xy * float2(w, h);
        float speed = length(motion);
        float2 dir = motion / max(speed, 1e-5);
        float3 wheel = .5 + .5 * float3(dir.x, dot(dir, float2(-.5, .8660254)), dot(dir, float2(-.5, -.8660254)));
        rgb = wheel * saturate(log2(1 + speed) / 4);
    }
    else if (pc.colorSource == EDITOR_DIRECT || pc.colorSource == EDITOR_VISIBILITY)
    {
        uint2 size;
        diffuse.GetDimensions(size.x, size.y);
        uint2 tap = min(uint2(uv * size), size - 1u);
        rgb = pc.colorSource == EDITOR_DIRECT ? diffuse[tap].rgb + specular[tap].rgb : specular[tap].aaa;
    }
    else if (mode == 0)
    {
        if (pc.packedExtent != 0)
            rgb = ResolveSceneColor(displayUV, uint2(w, h), UnpackExtent());
        else if (pc.colorSource == 2 || globalParams.displayProjection != globalParams.cameraProjection)
            rgb = SampleSceneColor(uv);
        else
        {
            rgb = pc.colorSource == 1 ? processedColor[p].rgb + processedSpecular[p].rgb : diffuse[p].rgb + specular[p].rgb;
            if (pc.bloomIntensity > 0)
                rgb += pc.bloomIntensity * bloom.SampleLevel(displaySampler, uv, 0).rgb;
        }
    }
    else if (mode == uint(ViewFlagsBits.AOVSpecular)) rgb = specular[p].rgb;
    else rgb = diffuse[p].rgb;
    if ((denoiser && diffuse[p].a == 0) || guideView || pc.colorSource == EDITOR_MOTION || pc.colorSource == EDITOR_VISIBILITY || pc.colorSource == EDITOR_PROBES)
        rgb = DisplaySRGB(saturate(rgb));
    else if (mode == 0)
        rgb = UberPostprocess(rgb, displayUV, pc.settings, gTextures3D[NonUniformResourceIndex(pc.displayTexture)], displaySampler);
    else if (denoiser || pc.colorSource == EDITOR_DIRECT || mode == uint(ViewFlagsBits.AOVDiffuse) || mode == uint(ViewFlagsBits.AOVSpecular) || mode == uint(ViewFlagsBits.SHARCRadiance))
    {
        PostprocessInfo pp; pp.Exposure = globalParams.camEV;
        rgb = Postprocess(rgb, pp, gTextures3D[NonUniformResourceIndex(pc.displayTexture)], displaySampler);
    }
    else rgb = EncodeDebug(rgb);
#endif
    if (pc.grid.a > 0.0 && IsMatrixProjection(globalParams.cameraProjection))
        rgb = lerp(rgb, DisplaySRGB(pc.grid.rgb), GridCoverage(uv, p, hi) * pc.grid.a);
    if (pc.selectionWordCount != 0 && !IsSelected(ids[p]))
    {
        // Keep a one-pixel outline even when adjacent display pixels skip over source IDs.
        float2 stride = max(1.f, displayPixel * float2(w, h));
        int2 prev = max(int2(uv * float2(w, h) - stride), 0);
        int2 next = min(int2(uv * float2(w, h) + stride), hi);
        if (IsSelected(ids[int2(prev.x, p.y)]) || IsSelected(ids[int2(next.x, p.y)]) ||
            IsSelected(ids[int2(p.x, prev.y)]) || IsSelected(ids[int2(p.x, next.y)]))
            rgb = lerp(rgb, DisplaySRGB(pc.outline.rgb), pc.outline.a);
    }
    return float4(rgb, 1);
}
