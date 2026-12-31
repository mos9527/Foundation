import ICommon;
import IFlags;
import IGPUScene;
import IBindless;
import IMath;
#include "ProbePreview.h"

[[vk::push_constant]] ProbePreviewPush pc;
RWTexture2D<float4> preview;

float3 CubeDirection(uint2 p)
{
    const uint side = kPreviewSide / 4;
    uint2 face = p / side;
    float2 q = 2 * (float2(p % side) + .5) / side - 1;
    if (face.y == 1)
    {
        if (face.x == 0) return float3(-1, -q.y, q.x);
        if (face.x == 1) return float3(q.x, -q.y, 1);
        if (face.x == 2) return float3(1, -q.y, -q.x);
        return float3(-q.x, -q.y, -1);
    }
    if (face.x != 1) return 0;
    return face.y == 0 ? float3(q.x, 1, q.y) : float3(q.x, -1, -q.y);
}

float4 DisplayLight(float3 value)
{
    float3 rgb = max(value, 0) * pc.exposure;
    return float4(pow(rgb / (1 + rgb), 1.0/2.2), 1);
}

#ifdef EDITOR_CAPTURE_PREVIEW
SamplerState cubeSampler;

[shader("compute")]
[numthreads(8,8,1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    float3 d = CubeDirection(pixel);
    float4 color = 0;
    if (any(d != 0))
        color = DisplayLight(gTexturesCube[NonUniformResourceIndex(pc.source)].SampleLevel(cubeSampler, normalize(d), pc.index).rgb);
    preview[pixel] = color;
}
#else
// Only SampleVolume and its dependencies are live. No camera, material, AO or sky fallback.
uniform UBO globalParams;
#define RASTER_PROBES
#define PROBE_PREVIEW
#include "ProbeLighting.h"

float4 ProbeCross(GSProbeVolume v, uint2 pixel)
{
    float3 d = CubeDirection(pixel);
    if (all(d == 0) || pc.index >= v.probes.count) return 0;
    uint address = Word(v.probes.offset + pc.index);
    if (address == ~0u) return 0;
    uint3 local = uint3(address, address >> 2, address >> 4) & 3;
    float basis[9];
    SHEvalBasis9(normalize(d), basis);
    return DisplayLight(EvaluateProbeSH(SampleProbeSH(v, address >> 6, float3(local)), basis));
}

float4 AtlasColor(GSProbeVolume v, uint3 p)
{
    uint tile = Linear(p / 4, uint3(v.atlasWidth, v.atlasWidth, 1));
    if (tile >= pc.tileCount) return 0;
    float3 value;
    if (pc.coefficient >= 9)
    {
        uint k = pc.coefficient - 9;
        uint slot = v.skyTextures[k / 4];
        if (slot == ~0u) return 0;
        value = gTextures3D[NonUniformResourceIndex(slot)].Load(int4(p,0))[k % 4];
    }
    else
    {
        // Use the renderer's RGB9E5 and FP16 layout.
        ProbeSH sh = SampleProbeSH(v, tile, float3(p % 4));
        value = sh.coeff[pc.coefficient];
        if (pc.channel) value = value[pc.channel - 1];
    }
    if (pc.coefficient % 9 == 0) return DisplayLight(value);
    return float4(saturate(.5 + .5 * value * pc.exposure), 1);
}

float4 Slice(GSProbeVolume v, uint2 pixel)
{
    float2 uv = (float2(pixel) + .5) / kPreviewSide;
    float3 q = pc.axis == 0 ? float3(0,uv) : pc.axis == 1 ? float3(uv.x,0,uv.y) : float3(uv,0);
    if (pc.mode == kIrradianceSlice)
    {
        q[pc.axis] = float(pc.slice) / (pc.shape[pc.axis] - 1);
        float3 g = v.extent * q;
        uint2 baseCell;
        if (!ProbeCovered(v, g, baseCell)) return 0;
        float3 p = v.origin + g.x*v.axes[0] + g.y*v.axes[1] + g.z*v.axes[2];
        float3 n = 0;
        n[pc.normal / 2] = (pc.normal & 1) ? -1 : 1;
        ProbeBasis basis = {};
        SHEvalBasis9(n, basis.diffuse);
        float support;
        Field f = SampleVolume(v, baseCell, g, p, n, basis, support);
        if (support <= 0) return 0;
        return DisplayLight(f.lighting.rgb);
    }
    uint3 a = uint3(q * pc.shape);
    a[pc.axis] = pc.slice;
    if (pc.mode == kAtlasSlice)
    {
        float4 c = AtlasColor(v,a);
        if (pc.outlines && c.a > 0)
        {
            float3 edge = frac(q * pc.shape * .25) * (4.0 * kPreviewSide) / pc.shape;
            edge[pc.axis] = 4;
            if (any(edge < 1.5)) c.rgb *= .35;
        }
        return c;
    }
    uint cell = pc.cellBase == 0 ? ProbeBaseCell(v,a / pc.octants).x :
        pc.cellBase + Linear(a / pc.octants, pc.shape / pc.octants);
    if (cell == ~0u) return 0;
    uint mask;
    if (pc.octants == 2)
    {
        uint i = v.visibility + kProbeVisibilityWords * cell;
        mask = MaskByte(uint2(Word(i), Word(i+1)), a & 1);
    }
    else mask = (Word(v.validityBits + cell / 4) >> (8 * (cell % 4))) & 255;
    return float4(lerp(float3(.08,.1,.13), float3(.35,.78,1), countbits(mask) / 8.0), 1);
}

[shader("compute")]
[numthreads(8,8,1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    GSProbeVolume v = GSLoad<GSProbeVolume>(volumes, pc.source);
    if (pixel.y < kPreviewSide)
        preview[pixel] = Slice(v, pixel);
    else
        preview[pixel] = ProbeCross(v, pixel - uint2(0,kPreviewSide));
}
#endif
