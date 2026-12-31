// Offsets are relative to this volume's table in the spatial buffer.
// Read the original cell before forwarding. A nonzero header without side
// flags has receiver planes ahead of the usual sparse XOR records.
uint SurfaceProbeMask(uint table, uint cell, float3 f, float3 site, float3 projection, out uint2 changes)
{
    changes = 0;
    if (table == ~0u) return 0;
#if !defined(PROBE_RECEIVER) && !defined(PROBE_PREVIEW)
    if (!globalParams.probeSharedVisibility) return 0;
#endif
    uint header = Word(table, cell);
    changes = uint2(header & 63u, header >> 6);
    if (!header || changes.x) return 0;
    uint descriptor = Word(table, changes.y);
    uint first = changes.y + 1;
    changes = uint2(descriptor & 63u, first + 2);
    uint side = descriptor >> 14;
    if (!any(projection != 0) || abs(f[side >> 1] - float(side & 1)) >= .25) return 0;
    // Match the actual surface before normal bias. A wall can continue
    // through the roof. Never use their joint mask on the far side.
    bool matched = false;
    [unroll] for (uint i = 0; i < 2; ++i)
    {
        uint packed = Word(table, first + i);
        float2 oct = float2(uint2(packed,packed >> 10) & 1023u) / 511.5f - 1;
        float3 n = unpackUnitOctahedralSnorm(oct);
        float d = float(packed >> 20) / 2047.5f - 1;
        float dist = dot(n, site - .5) - d;
        if (dist < -.004) return 0;
        matched |= dist <= .004 && dot(n, projection) >= .999 * length(projection);
    }
    if (!matched) return 0;
    uint mask = (descriptor >> 6) & 255u;
    CornerVisibility v = UnpackProbeMask(mask);
    return dot(lerp(v.lowX, v.highX, f.x), ProbeYZWeights(f)) >= 1e-6 ? mask : 0;
}

bool FilterSharedFaces(uint table, uint2 changes, uint2 masks, uint3 octant, float3 f, float3 halfStep,
                       float cutoff, float3 stepSize, inout CornerVisibility visibility)
{
    uint header = changes.x;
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
        uint address = changes.y + 2 * countbits(header & (bit - 1));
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
