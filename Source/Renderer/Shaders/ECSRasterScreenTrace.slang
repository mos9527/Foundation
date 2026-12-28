// Intersect stochastic diffuse and glossy rays with the current frame's depth pyramid.
#include "IRasterScreenLighting.slang"

RWTexture2DArray<uint> hitPixels;

void ClipPlane(float origin, float slope, inout float first, inout float last)
{
    if (slope > 0)
        first = max(first, -origin / slope);
    else if (slope < 0)
        last = min(last, -origin / slope);
    else if (origin < 0)
        last = -1;
}

// See FidelityFX SSSR (Intersection) for hierarchical traversal and EEVEE for screen-space ray tracing.
// https://gpuopen.com/manuals/fidelityfx_sdk/techniques/stochastic-screen-space-reflections/#intersection
// https://github.com/blender/blender/blob/main/source/blender/draw/engines/eevee/shaders/eevee_ray_trace.bsl.hh
uint TraceHiZ(uint2 sourcePixel, uint2 extent, float3 viewOrigin, float3 viewDirection,
              float3 direction, float maxDistance, float thickness)
{
    float4 h = mul(globalParams.proj, float4(viewOrigin, 1));
    float4 d = mul(globalParams.proj, float4(viewDirection, 0));
    float first = 0, last = maxDistance;
    ClipPlane(h.w + h.x, d.w + d.x, first, last);
    ClipPlane(h.w - h.x, d.w - d.x, first, last);
    ClipPlane(h.w + h.y, d.w + d.y, first, last);
    ClipPlane(h.w - h.y, d.w - d.y, first, last);
    ClipPlane(h.z, d.z, first, last);
    ClipPlane(h.w - h.z, d.w - d.z, first, last);
    if (last <= first) return ~0u;

    float4 a = h + d * first, b = h + d * last;
    float2 start = (a.xy / a.w * float2(.5f, -.5f) + .5f) * extent;
    float2 end = (b.xy / b.w * float2(.5f, -.5f) + .5f) * extent;
    float2 delta = end - start;
    float span = max(abs(delta.x), abs(delta.y));
    if (span < 1e-4f) return ~0u;
    float2 step = delta / span;
    // Interpolate view Z / W and 1 / W across the projected segment.
    float2 depthStart = float2(-(viewOrigin.z + first * viewDirection.z), 1) / a.w;
    float2 depthEnd = float2(-(viewOrigin.z + last * viewDirection.z), 1) / b.w;
    float2 depthStep = (depthEnd - depthStart) / span;

    float s = 0;
    int mip = 0;
    for (uint visit = 0; visit < 96 && s < span; ++visit)
    {
        float2 pos = start + s * step;
        // Select the cell on the forward side when landing exactly on a boundary.
        int2 pixel = int2(floor(pos + sign(step) * .001f));
        if (any(pixel < 0) || any(pixel >= int2(extent))) break;
        int2 cell = pixel >> mip;
        float2 boundary = (cell + int2(step > 0)) * (1 << mip);
        float2 toEdge = float2(abs(step.x) > 1e-7f ? (boundary.x - pos.x) / step.x : span,
                               abs(step.y) > 1e-7f ? (boundary.y - pos.y) / step.y : span);
        float next = min(span, s + max(.001f, min(toEdge.x, toEdge.y)));
        float2 za = depthStart + s * depthStep, zb = depthStart + next * depthStep;
        float surface = screenHiZ.Load(int3(cell, mip));
        if (za.x >= surface * za.y || zb.x >= surface * zb.y)
        {
            if (mip > 0)
            {
                --mip;
                continue;
            }
            if (any(uint2(pixel) != sourcePixel))
            {
                // Stop at a foreground occluder if the whole ray segment is behind its depth slab.
                float back = surface + max(.0001f, thickness * surface);
                if (za.x > back * za.y && zb.x > back * zb.y) return ~0u;
                float3 normal = unpackUnitOctahedralSnorm(RT1.Load(int3(pixel, 0)).xy * 2 - 1);
                if (dot(normal, -direction) > EPS)
                    return uint(pixel.y) * extent.x + uint(pixel.x);
                // A visible back face still occludes any surface farther along the ray.
                return ~0u;
            }
        }
        s = next;
        mip = min(mip + 1, int(kScreenHiZMipLevels) - 1);
    }
    return ~0u;
}

uint ScreenIntersection(uint2 pixel, uint2 extent, float3 p, float3 n, float3 direction,
                        float bias, float maxDistance, float thickness)
{
    float3 viewOrigin = mul(globalParams.view, float4(p + bias * n, 1)).xyz;
    float3 viewDirection = mul((float3x3)globalParams.view, direction);
    return TraceHiZ(pixel, extent, viewOrigin, viewDirection, direction, maxDistance, thickness);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 tap : SV_DispatchThreadID)
{
    uint2 size;
    uint layers;
    hitPixels.GetDimensions(size.x, size.y, layers);
    if (any(tap >= size)) return;
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    uint2 pixel = RasterSamplePixel(tap, extent, size);
    float viewZ = screenHiZ.Load(int3(pixel, 0));
    float z = depth.Load(int3(pixel, 0));
    float3 p = ReconstructScreenPosition(pixel, z, extent, globalParams.inverseViewProj);
    float3 v = SurfaceToCamera(globalParams, p);
    float4 material = RT0[pixel], packed = RT1[pixel];
    float3 n = unpackUnitOctahedralSnorm(packed.xy * 2 - 1);
    bool surface = z > EPS && !RasterUnlit(packed) && viewZ > 0 && viewZ < kPTDenoisingRange && dot(n, v) > 0;
    uint diffuseCount = pc.diffuseEnabled != 0 ? pc.diffuse.samples : 0;
    PCG rng = PCG(pixel, globalParams.frameNumber, 0u);
    for (uint i = 0; i < diffuseCount; ++i)
    {
        uint hit = ~0u;
        if (surface && any(ScreenDiffuseAlbedo(material, packed) > EPS))
        {
            float2 sample = rng.sample2D();
            sample.x = (i + sample.x) / float(diffuseCount);
            float3 wi = quatRotateToZ(n).conjugate().rotate(SampleCosineHemisphere(sample));
            hit = ScreenIntersection(pixel, extent, p, n, wi, pc.diffuse.originBias,
                                     pc.diffuse.maxDistance, pc.diffuse.depthTolerance);
        }
        hitPixels[uint3(tap, i)] = hit;
    }
    if (pc.specularEnabled != 0)
    {
        uint hit = ~0u;
        if (surface && ReflectionBlend(material.a) > 0 &&
            (globalParams.dbgMaterialFlags & uint(MaterialFlagsBits.DbgDiffuseOnly)) == 0)
        {
            float3 direction, throughput;
            if (SampleGlossy(pixel, n, v, material.a, float3(1), direction, throughput))
                hit = ScreenIntersection(pixel, extent, p, n, direction, pc.originBias,
                                         pc.maxDistance, pc.depthTolerance);
        }
        hitPixels[uint3(tap, diffuseCount)] = hit;
    }
}
