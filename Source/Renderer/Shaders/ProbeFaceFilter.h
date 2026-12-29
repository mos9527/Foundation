// Offsets are relative to this volume's table in the spatial buffer.
// Six side bits select sparse XOR masks in -X,+X,-Y,+Y,-Z,+Z order.

bool FilterSharedFaces(uint table, uint cell, uint2 masks, uint3 octant, float3 f, float3 halfStep,
                       float cutoff, float3 stepSize, inout CornerVisibility visibility)
{
    if (table == ~0u) return false;
#if !defined(PROBE_RECEIVER) && !defined(PROBE_PREVIEW)
    if (!globalParams.probeSharedVisibility) return false;
#endif
    uint header = Word(table, cell);
    if (!header) return false;
    // Keep only nearby faces tangent to the receiver. Most cells can skip
    // the front mask and the sparse face records altogether.
    float3 distance = min(f, 1 - f);
    uint3 bits = uint3(1, 4, 16) << uint3(f > .5);
    uint3 active = select((distance < .25) & (abs(halfStep) <= .05 * stepSize), bits, uint3(0));
    uint faces = header & (active.x | active.y | active.z);
    if (!faces) return false;

    // A clear segment from a quadrant center doesn't guarantee that the
    // corner is on the receiver side of a beam or a wall. Repeat its eight
    // front-facing bits in each octant byte.
    uint front = FrontProbeMask(halfStep, cutoff) * 0x01010101u;
    // Evaluate each surviving face against the original mask in X, Y, Z order.
    CornerVisibility sum = {};
    float total = 0;
    [loop] for (; faces; faces &= faces - 1)
    {
        uint faceIndex = firstbitlow(faces);
        uint a = faceIndex >> 1;
        uint bit = 1u << faceIndex;
        float d = distance[a];
        uint address = (header >> 6) + 2 * countbits(header & (bit - 1));
        uint2 flips = uint2(Word(table, address), Word(table, address + 1)) & front;
        if (!any(flips != 0)) continue;
        uint unused;
        CornerVisibility corrected = FilterProbeMasks(masks ^ flips, octant, f, halfStep, cutoff, unused);
        float w = 1 - smoothstep(0.f, .25f, d);

        // Fading out the last visible corner can amplify a tiny weight on
        // the far side of the cell. Ease out removals as support on the
        // shared face falls below the weight of one of four equal corners.
        float3 face = f;
        face[a] = float(faceIndex & 1u);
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
