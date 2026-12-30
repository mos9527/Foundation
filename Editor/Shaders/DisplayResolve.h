#pragma once

// SampleSceneColor reads linear light at a render UV. Integrate in the display lens frame
// so that the viewport and raw HDR export use the same footprint before tone mapping.
float3 ResolveSceneColor(float2 displayUV, uint2 sourceSize, uint2 targetSize)
{
    // An aligned 2x2 box is exactly one bilinear lookup for an unwarped image.
    if (globalParams.displayProjection == globalParams.cameraProjection && all(sourceSize == 2u * targetSize))
        return SampleSceneColor(displayUV);

    // A box up to two texels wide overlaps at most three texels per axis. Distribute the
    // middle texel between two equal-weight linear taps according to the outer overlaps.
    float2 width = float2(sourceSize) / targetSize;
    float2 center = displayUV * sourceSize;
    float2 phase = frac(center);
    float2 middle = floor(center) + .5f;
    float2 lo = (middle - saturate(1 - 2 * phase / width)) / sourceSize;
    float2 hi = (middle + saturate(1 - 2 * (1 - phase) / width)) / sourceSize;
    float3 sum = 0;
    [unroll] for (uint i = 0; i < 4; ++i)
    {
        float2 tap = float2(i & 1u ? hi.x : lo.x, i & 2u ? hi.y : lo.y);
        float2 uv;
        if (DisplayToRenderUV(globalParams, tap, uv))
            sum += SampleSceneColor(uv);
    }
    return sum * .25f;
}
