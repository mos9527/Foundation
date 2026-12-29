// Offsets are relative to this volume's table in the spatial buffer.
// Six side bits select sparse XOR masks in -X,+X,-Y,+Y,-Z,+Z order.

bool FilterSharedFaces(uint table, uint cell, uint2 masks, uint3 octant, float3 f, float3 halfStep,
                       float cutoff, float3 stepSize, inout CornerVisibility visibility)
{
    if (table == ~0u) return false;
#if !defined(PROBE_RECEIVER) && !defined(PROBE_PREVIEW)
    if (!globalParams.probeSharedVisibility) return false;
#endif
    uint header = Word(table + cell);
    if (!header) return false;

    // A clear segment from a quadrant center doesn't guarantee that the
    // corner is on the receiver side of a beam or a wall. Repeat its eight
    // front-facing bits in each octant byte.
    uint front = FrontProbeMask(halfStep, cutoff) * 0x01010101u;
    // Only approach faces along the receiver plane. Evaluate every axis
    // against the original mask so edges do not depend on traversal order.
    CornerVisibility sum = {};
    float total = 0;
    [loop] for (uint a = 0; a < 3; ++a)
    {
        float d = min(f[a], 1 - f[a]);
        uint bit = 1u << (2 * a + uint(f[a] > .5));
        if (!(header & bit) || d >= .25 || abs(halfStep[a]) > .05 * stepSize[a]) continue;
        uint address = table + (header >> 6) + 2 * countbits(header & (bit - 1));
        uint2 flips = uint2(Word(address), Word(address + 1)) & front;
        if (!any(flips != 0)) continue;
        uint unused;
        CornerVisibility corrected = FilterProbeMasks(masks ^ flips, octant, f, halfStep, cutoff, unused);
        float w = 1 - smoothstep(0.f, .25f, d);

        // Fading out the last visible corner can amplify a tiny weight on
        // the far side of the cell. Ease out removals as support on the
        // shared face falls below the weight of one of four equal corners.
        float3 face = f;
        face[a] = float(f[a] > .5);
        float support = dot(lerp(corrected.lowX, corrected.highX, face.x), ProbeYZWeights(face));
        float remove = smoothstep(0.f, .25f, support);
        float4 lo = corrected.lowX - visibility.lowX;
        float4 hi = corrected.highX - visibility.highX;
        sum.lowX += w * (max(lo, 0) + remove * min(lo, 0));
        sum.highX += w * (max(hi, 0) + remove * min(hi, 0));
        total += w;
    }
    if (!any(sum.lowX != 0) && !any(sum.highX != 0)) return false;
    float4 low = saturate(visibility.lowX + sum.lowX / max(total, 1));
    float4 high = saturate(visibility.highX + sum.highX / max(total, 1));
    // Never manufacture a hole that would select a coarser level.
    if (dot(lerp(low, high, f.x), ProbeYZWeights(f)) < 1e-6) return false;
    visibility.lowX = low;
    visibility.highX = high;
    return true;
}
