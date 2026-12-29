/**
 * @file
 * @brief Interpolate probe lighting with per-octant corner visibility.
 * The methods below illustrate other ways to reduce light leaks. Here the baker traces rays
 * from each octant to the cell corners and the shader filters their visibility masks.
 *
 * @note References:
 *  - Distance moments in Dynamic Diffuse Global Illumination with Ray-Traced Irradiance Fields
 *    - https://jcgt.org/published/0008/02/01/
 *  - Scaling Probe-Based Real-Time Dynamic Global Illumination for Production and the RTXGI lookup
 *    - https://arxiv.org/abs/2009.10796
 *    - https://github.com/NVIDIAGameWorks/RTXGI-DDGI/blob/main/rtxgi-sdk/shaders/ddgi/Irradiance.hlsl#L90-L171
 *  - Unity APV virtual offsets and rendering layer masks
 *    - https://github.com/Unity-Technologies/Graphics/blob/557f6ac22b948284f57ffae6a789751fd1f63620/Packages/com.unity.render-pipelines.core/Editor/Lighting/ProbeVolume/VirtualOffset/TraceVirtualOffset.urtshader#L65-L119
 *    - https://github.com/Unity-Technologies/Graphics/blob/557f6ac22b948284f57ffae6a789751fd1f63620/Packages/com.unity.render-pipelines.core/Editor/Lighting/ProbeVolume/RenderingLayerMask/TraceRenderingLayerMask.urtshader#L21-L85
 */

#pragma once
#ifdef PROBE_RECEIVER
// Bake-time lookup of a single probe's linear weight, without SH textures.
ByteAddressBuffer spatial;
uint ProbeMode() { return 0; }
// The bake owns one contiguous upload buffer. Only committed GPUScene
// volumes use paged address tables.
uint Word(uint base, uint offset = 0) { return spatial.Load(4 * (base + offset)); }
#else
#include "ProbeSH.h"

ByteAddressBuffer volumes;
ByteAddressBuffer spatial;
// Each spatial array is a single contiguous GPUScene allocation, even
// across logical pages. Resolve its common base before applying lane offsets.
uint Word(uint base, uint offset = 0)
{
    uint64_t address = GSResolveElementAddress<uint>(spatial, base);
    return Ptr<uint, Access.Read, AddressSpace.Device>(address)[offset];
}
#ifdef PROBE_METRICS
ByteAddressBuffer measurements;
struct ProbeDisplay { uint mode; uint row; uint count; float scale; };
[[vk::push_constant]] ProbeDisplay display;
#elif defined(RASTER_PROBES)
[[SpecializationConstant]] uint probeOptions;
static const bool kNormalizeReflections = (probeOptions & kProbeNormalize) != 0;
#elif defined(FOG_PROBES)
static const bool kNormalizeReflections = false;
#else
struct ProbeDisplay { uint mode; };
[[vk::push_constant]] ProbeDisplay display;
static const bool kNormalizeReflections = false;
#endif

uint ProbeMode()
{
#if defined(RASTER_PROBES) || defined(FOG_PROBES)
    return 0;
#else
    return display.mode;
#endif
}

#ifndef PROBE_METRICS
bool ProbeOcclusion()
{
#ifdef RASTER_PROBES
    return (probeOptions & kProbeSkyOcclusion) != 0;
#elif defined(FOG_PROBES)
    return false;
#else
    return display.mode == 6;
#endif
}
#endif

#ifdef PROBE_EXACT
RaytracingAccelerationStructure probeTLAS;
#endif
#endif

uint Linear(uint3 p, uint3 n) { return p.x+n.x*(p.y+n.y*p.z); }

float3 ProbeGridPosition(GSProbeVolume v, float3 world)
{
    float3 d = world - v.origin;
    return float3(dot(v.dual[0].xyz,d),dot(v.dual[1].xyz,d),dot(v.dual[2].xyz,d));
}

#ifdef PROBE_EXACT
#include "ProbeSegment.h"

bool VisibleCorner(float3 receiver, float3 target)
{
    RayDesc r;
    if (!ProbeVisibilitySegment(receiver, target, r)) return true;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
    q.TraceRayInline(probeTLAS, RAY_FLAG_NONE, uint(GSRayMask::Mesh), r);
    while(q.Proceed()) {}
    return q.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
}
#endif

// Project the isotropic GGX environment prefilter (N=V=R) onto the L1 and L2
// zonal bands. Rational fits to E[P_l(NoL)] for GGX half vectors weighted
// by max(NoL,0), alpha = r^2. Max absolute band error < .001 on [0,1].
// The DC band stays unchanged, so a fully open sky stays open at any roughness.
float2 SkyBandWeights(float r)
{
    return 1 - r*r*r * (float2(1.51518, 4.08219) - r * float2(.59918, 1.63077)) /
        (1 + r * (float2(-1.16858, -1.43967) + r * float2(2.91770, 3.71057)));
}

#ifdef PROBE_RECEIVER
struct ProbeBasis { uint target; };
#else
struct ProbeBasis { float diffuse[9]; float mirror[9]; float2 skyBands; };
#endif
struct Field { float4 lighting; float3 reflected; float total; float valid; };

#if !defined(PROBE_METRICS) && !defined(PROBE_RECEIVER)
void AddProbeLight(inout Field result, GSProbeVolume v, uint tile, float3 local, float weight, ProbeBasis basis)
{
    ProbeSH sh = SampleProbeSH(v, tile, local);
    result.lighting.rgb += EvaluateProbeSH(sh, basis.diffuse) * weight;
    if (kNormalizeReflections)
        result.reflected += EvaluateProbeSH(sh, basis.mirror) * weight;
    if (ProbeOcclusion() && v.skyTextures[0] != ~0u)
    {
        float3 uvw = ProbeUVW(v, tile, local);
        float4 a = gTextures3D[NonUniformResourceIndex(v.skyTextures[0])].SampleLevel(probeSampler, uvw, 0);
        float4 b = gTextures3D[NonUniformResourceIndex(v.skyTextures[1])].SampleLevel(probeSampler, uvw, 0);
        float c = gTextures3D[NonUniformResourceIndex(v.skyTextures[2])].SampleLevel(probeSampler, uvw, 0).x;
        float l1 = 0, l2 = c * basis.mirror[8];
        [unroll] for (uint j = 1; j < 4; ++j) l1 += a[j] * basis.mirror[j];
        [unroll] for (uint k = 0; k < 4; ++k) l2 += b[k] * basis.mirror[k+4];
        float sky = a.x * basis.mirror[0] + dot(float2(l1, l2), basis.skyBands);
        result.lighting.a += (1 - sky) * weight;
    }
}
#endif

uint ProbeCellIndex(uint3 dims, uint3 cell, uint brick, uint3 local)
{
    return brick == ~0u ? Linear(cell, dims) : dims.x * dims.y * dims.z + brick * 27 + Linear(local, uint3(3));
}

uint ProbeCornerID(GSProbeVolume volume, uint3 size, uint3 cell, uint brick, uint3 local, uint3 corner)
{
    return brick == ~0u ? Linear(cell + corner, size) :
        Word(volume.bricks, brick * 64 + Linear(local + corner, uint3(4)));
}

uint ProbeValidityMask(GSProbeVolume volume, uint3 size, uint3 cell, uint brick, uint3 local)
{
    if (volume.validityBits == ~0u) return 255u;
#if defined(PROBE_EXACT) || (!defined(RASTER_PROBES) && !defined(PROBE_METRICS) && !defined(FOG_PROBES))
    // Exact rays and the Validity view ignore baked octant occlusion.
    if (volume.visibility != ~0u)
    {
        uint mask = 0;
        [unroll] for (uint i = 0; i < 8; ++i)
        {
            uint3 corner = uint3(i, i >> 1, i >> 2) & 1;
            uint id = ProbeCornerID(volume, size, cell, brick, local, corner);
            mask |= ((Word(volume.validityBits, id / 32) >> (id & 31)) & 1u) << i;
        }
        return mask;
    }
#endif
    uint index = ProbeCellIndex(size - 1, cell, brick, local);
    return (Word(volume.validityBits, index / 4) >> (8 * (index & 3))) & 255u;
}

#ifndef PROBE_EXACT
// One visibility per corner, grouped by X with YZ varying within each vector.
struct CornerVisibility { float4 lowX; float4 highX; };

CornerVisibility UnpackProbeMask(uint mask)
{
    uint4 pairs = mask.xxxx >> uint4(0,2,4,6);
    CornerVisibility v = {float4(pairs & 1), float4((pairs >> 1) & 1)};
    return v;
}

uint MaskByte(uint2 masks, uint3 tap)
{
    return ((tap.z ? masks.y : masks.x) >> (8 * tap.x + 16 * tap.y)) & 255u;
}

bool HasEmptyOctant(uint2 masks)
{
    return any(((masks - 0x01010101u) & ~masks & 0x80808080u) != 0);
}

// A single nonempty mask blended with empty taps still has binary relative
// weights. Return ~0u only when different nonempty masks contribute.
CornerVisibility FilterProbeMasks(uint2 masks, uint3 octant, float3 f, float3 halfStep, float cutoff, out uint mask)
{
    mask = masks.x & 255u;
    if (masks.x == masks.y && masks.x == mask * 0x01010101u)
        return UnpackProbeMask(mask);
    float3 t = smoothstep(float3(.25), float3(.75), f);
    uint3 fixedHigh = select(t >= 1, uint3(1), uint3(0));
    uint3 active = select((t > 0) & (t < 1), uint3(1), uint3(0));
    uint axes = active.x | (active.y << 1) | (active.z << 2);
    if (!axes)
    {
        mask = MaskByte(masks, octant);
        return UnpackProbeMask(mask);
    }

    // Enumerate just the subsets of the transition axes (2, 4 or 8 taps).
    // Only centers on the receiver side participate, including empty masks.
    CornerVisibility sum = {};
    float total = 0;
    mask = 0;
    [loop] for (uint bits = axes; ; bits = (bits - 1) & axes)
    {
        uint3 tap = fixedHigh | (uint3(bits, bits >> 1, bits >> 2) & 1);
        if (dot(float3(tap), halfStep) >= cutoff)
        {
            float3 w = lerp(1-t, t, float3(tap));
            float weight = w.x * w.y * w.z;
            uint bitsAtTap = MaskByte(masks, tap);
            if (bitsAtTap && mask != bitsAtTap)
                mask = mask == 0 ? bitsAtTap : ~0u;
            CornerVisibility v = UnpackProbeMask(bitsAtTap);
            sum.lowX += weight * v.lowX;
            sum.highX += weight * v.highX;
            total += weight;
        }
        if (!bits) break;
    }
    // The forward correction can select a center outside the filter footprint.
    if (total == 0)
    {
        mask = MaskByte(masks, octant);
        return UnpackProbeMask(mask);
    }
    sum.lowX /= total;
    sum.highX /= total;
    return sum;
}

// Projection onto a shared face or edge can zero out otherwise visible corners.
uint ContributingProbeMask(uint mask, float3 f)
{
    mask &= f.x == 0 ? 0x55u : f.x == 1 ? 0xaau : 0xffu;
    mask &= f.y == 0 ? 0x33u : f.y == 1 ? 0xccu : 0xffu;
    mask &= f.z == 0 ? 0x0fu : f.z == 1 ? 0xf0u : 0xffu;
    return mask;
}

// Unity APV QualityLeakReduction groups one binary mask for trilinear sampling.
// Filtered weights here can also select a partition precomputed across all eight octants.
// https://github.com/Unity-Technologies/Graphics/blob/09e812d2cbd497aa507fe67c07319cd9e384388c/Packages/com.unity.render-pipelines.core/Runtime/Lighting/ProbeVolume/ProbeVolume.hlsl#L576-L615
uint ProbeGroups(GSProbeVolume volume, uint index, uint mask, float3 f)
{
    if (mask == 255u) return 255u;
    if (mask == ~0u)
    {
        uint packed = Word(volume.cellPartitions, index / 8);
        uint id = (packed >> (4 * (index & 7))) & 15u;
        return Word(volume.partitionLUT, 256 + id);
    }
    return Word(volume.partitionLUT, ContributingProbeMask(mask, f));
}
#endif

uint BrickAt(GSProbeVolume v, uint3 dims, uint3 p, bool nested)
{
    uint brick = Word(v.cells, Linear(nested ? p / 3 : p, dims));
    if (nested && brick != ~0u)
        brick = Word(v.children, brick * 27 + Linear(p % 3, uint3(3)));
    return brick;
}

#ifndef PROBE_EXACT
float4 ProbeYZWeights(float3 f)
{
    return float4(1-f.y, f.y, 1-f.y, f.y) * float4(1-f.z, 1-f.z, f.z, f.z);
}

// A front-facing octant center does not guarantee its probes are in front of the receiver.
uint FrontProbeMask(float3 halfStep, float cutoff)
{
    float4 side = 2 * float4(0, halfStep.y, halfStep.z, halfStep.y + halfStep.z)
                - dot(float3(.5), halfStep) - cutoff;
    uint4 pairs = uint4(side >= 0) | (uint4(side + 2 * halfStep.x >= 0) << 1);
    return dot(pairs, uint4(1, 4, 16, 64));
}

bool PreferSharedFace(uint mask, uint shared, float3 f, uint front)
{
    if (!shared || (shared & ~front)) return false;
    CornerVisibility candidate = UnpackProbeMask(shared);
    CornerVisibility local = UnpackProbeMask(mask);
    float4 yz = ProbeYZWeights(f);
    float weight = dot(lerp(local.lowX, local.highX, f.x), yz);
    float replacement = dot(lerp(candidate.lowX, candidate.highX, f.x), yz);
    return replacement > 3 * weight;
}

// Prefer the original tangential candidates before considering a closer oblique face.
uint SharedFaceMask(uint faces, uint3 octant, float3 distance, float3 side, bool3 tangent = bool3(false))
{
    bool3 eligible = (distance < .25) & (side >= 0) & ((faces & uint3(0xf,0xf0,0xf00)) != 0);
    if (!any(eligible)) return 0;
    if (any(eligible & tangent)) eligible &= tangent;
    float3 d = select(eligible, distance, float3(1));
    uint a = d.x <= min(d.y,d.z) ? 0 : d.y <= d.z ? 1 : 2;
    uint bits = (faces >> (4 * a)) & 15u;
    if (a < 2) bits = (bits | bits << 2) & 0x33;
    if (a == 0) bits = (bits | bits << 1) & 0x55;
    return bits << (octant[a] << a);
}

// All octant centers can miss an open strip along a wall and see only the opposite face.
uint RecoverProbeMask(uint table, uint index, uint mask, uint3 octant, float3 f, float3 halfStep,
                      float cutoff, float3 step, uint crossed)
{
    float3 distance = select(octant != 0, 1-f, f);
    float3 advance = select(octant != 0, halfStep, -halfStep);
    float3 side = dot(float3(octant), halfStep) + advance - cutoff;
    uint o = octant.x + 2 * octant.y + 4 * octant.z;
    uint shared = (Word(table, index + 2 + octant.z) >> (8 * (o & 3))) & 255u;
    uint edges = (Word(table, index + 4) >> (4 * o)) & 15u;
    if (!(shared | edges)) return 0;
    if (!mask) return SharedFaceMask(shared | (edges << 8), octant, distance, side);

    // A mapped normal can admit an octant with support entirely behind the surface.
    uint front = FrontProbeMask(halfStep, cutoff);
    uint contributing = ContributingProbeMask(mask, f);
    bool allBehind = contributing != 0 && !(contributing & front);
    bool3 tangent = (distance < .25) & (abs(halfStep) <= .05 * step);
    if (countbits(mask) < 4)
    {
        if (crossed) return 0;
        if (!allBehind) distance = select(tangent, distance, float3(1));
        shared = SharedFaceMask(shared | (edges << 8), octant, distance, side, tangent);
    }
    else
    {
        uint axis = (mask == 0x55 || mask == 0xaa) ? 0 : (mask == 0x33 || mask == 0xcc) ? 1 : 2;
        if (distance[axis] >= .25 || side[axis] < 0) return 0;
        if (shared)
        {
            if (!tangent[axis] && !allBehind) return 0;
            // After a forward crossing, require a blind face in the original cell.
            if (crossed && (!(crossed & edges) || countbits(crossed) != 1)) return 0;
        }
        else
        {
            // At a blind corner the diagonal shares just the two probes on the edge.
            if (crossed || !tangent[axis]) return 0;
            tangent[axis] = false;
            if (!any(tangent)) return 0;
            uint other = tangent.x ? 0 : tangent.y ? 1 : 2;
            if (side[axis] + advance[other] < 0) return 0;
            uint pair = edges >> (2 * (other - uint(other > axis)));
            uint fixed = (1u << axis) | (1u << other);
            shared = ((pair & 1) << (o & fixed)) | (((pair >> 1) & 1) << (o | (7u ^ fixed)));
        }
    }
    return PreferSharedFace(mask, shared, f, front) ? shared : 0;
}
#endif

// A baked ray starts at the octant center, which can be behind the receiver
// even after bias. Step toward the front along the most effective grid axis.
int3 ForwardOctant(uint3 cell, uint3 bounds, uint3 octant, float3 projection, float behind)
{
    int3 direction = select(projection < 0, int3(-1), int3(1));
    int3 next = int3(2 * cell + octant) + direction;
    float3 gain = select((next >= 0) & (next < int3(2 * bounds)), abs(projection) * .5, float3(0));
    int3 offset = 0;
    // Two steps can be necessary on a diagonal. Never leave the volume.
    [unroll] for (uint i = 0; i < 2; ++i)
    {
        float best = max(gain.x, max(gain.y, gain.z));
        if (behind <= 0 || best <= 0) break;
        int3 axis = gain.x == best ? int3(1,0,0) : gain.y == best ? int3(0,1,0) : int3(0,0,1);
        offset += direction * axis;
        behind -= best;
        gain = select(axis != 0, float3(0), gain);
    }
    // At an outer face there may be no front sample. Avoid a lateral jump
    // driven by a small tangential component of the shading normal.
    return behind > 0 ? int3(octant) : int3(octant) + offset;
}

#ifndef PROBE_EXACT
#include "ProbeFaceFilter.h"
#endif

Field SampleLevelSH(GSProbeVolume volume, uint3 size, float3 step, float3 p, float4 plane,
                    uint3 cell, float3 f, uint brick, uint3 subCell, uint scale, ProbeBasis basis)
{
    bool fine = brick != ~0u;
    uint3 local = cell % 3;
    if (fine)
    {
        local = min(uint3(3*f), uint3(2));
        f = 3*f - float3(local);
    }
#ifndef PROBE_EXACT
    uint3 octant = select(f >= .5, uint3(1), uint3(0));
    // The low octant center is at (.25,.25,.25). Express the receiver plane
    // relative to it so the same half-space test applies to every filter tap.
    float3 halfStep = .5 * plane.xyz;
    float cutoff = dot(f - .25, plane.xyz) - plane.w * scale;
    float behind = cutoff - dot(float3(octant), halfStep);
    uint3 current = fine ? cell * scale + 3 * subCell + local : cell;
    uint crossed = 0;
    if (behind > 1e-5 * scale)
    {
        int3 o = ForwardOctant(current, (size-1) * scale, octant, plane.xyz, behind);
        int3 shift = select(o < 0, int3(-1), select(o > 1, int3(1), int3(0)));
        octant = uint3(o - 2 * shift);
        if (any(shift != 0))
        {
            // Each mask addresses its own corners. On a crossing use the
            // destination tile and project onto the shared face or edge.
            uint3 moved = uint3(int3(current) + shift);
            if (!fine) cell = moved;
            else if (any(moved / 3 != current / 3))
            {
                brick = BrickAt(volume, size-1, moved / 3, scale == 9);
                if (brick == ~0u) return (Field)0;
            }
            local = moved % 3;
            crossed = dot(uint3(abs(shift)), uint3(1,2,4));
            // Move the plane into the destination cell before clamping the SH position.
            cutoff -= dot(float3(shift), plane.xyz);
            f = saturate(f - float3(shift));
        }
    }
#endif
    uint3 coarse = (size + 1) / 3;
    uint tile = volume.atlasBase + (fine ? coarse.x * coarse.y * coarse.z + brick : Linear(cell / 3, coarse));
    Field result = {};
#ifdef PROBE_EXACT
    uint mask = ProbeValidityMask(volume, size, cell, brick, local);
#else
    CornerVisibility visibility;
    uint mask, cellIndex = 0;
    bool faceAdjusted = false;
    if (volume.visibility != ~0u && ProbeMode() != 2)
    {
        // Forward correction may have crossed into a different cell or brick.
        cellIndex = ProbeCellIndex(size - 1, cell, brick, local);
        cutoff -= 1e-5 * scale;
        uint index = kProbeVisibilityWords * cellIndex;
        uint2 masks = uint2(Word(volume.visibility, index), Word(volume.visibility, index + 1));
        visibility = FilterProbeMasks(masks, octant, f, halfStep, cutoff, mask);
        uint shared = 0;
        if (!mask || (mask < 255u && mask == MaskByte(masks, octant) && !HasEmptyOctant(masks)))
            shared = RecoverProbeMask(volume.visibility, index, mask, octant, f, halfStep, cutoff, step, crossed);
        if (shared)
        {
            mask = shared;
            visibility = UnpackProbeMask(mask);
        }
        else if (!crossed && mask)
            faceAdjusted = FilterSharedFaces(volume.sharedFaces, cellIndex, masks, octant, f, halfStep,
                                             cutoff, step, visibility);
    }
    else
    {
        mask = ProbeValidityMask(volume, size, cell, brick, local);
        visibility = UnpackProbeMask(mask);
        if (ProbeMode() == 2) result.valid = countbits(mask) / 8.0;
    }
#endif
#if !defined(PROBE_METRICS) && !defined(PROBE_EXACT) && !defined(PROBE_RECEIVER)
    float4 yz = ProbeYZWeights(f);
    float4 low = visibility.lowX * (yz * (1-f.x));
    float4 high = visibility.highX * (yz * f.x);
    float total = dot(low + high, float4(1));
    if (total < 1e-6) return result;
    result.total = total;
    // Each group is separable, so its centroid reproduces the individual
    // corner weights. Combine the groups before clamping SH or sky visibility.
    // Baked partitions assume the original masks. An X pair is always separable.
    uint groups = faceAdjusted ? 0xc0300c03u : ProbeGroups(volume, cellIndex, mask, f);
    [loop] for (; groups; groups >>= 8)
    {
        CornerVisibility group = UnpackProbeMask(groups);
        float4 hi = high * group.highX;
        float4 row = low * group.lowX + hi;
        float weight = dot(row, float4(1));
        if (weight <= 0) continue;
        float3 uvw = saturate(float3(dot(hi, float4(1)), row.y + row.w, row.z + row.w) / weight);
        AddProbeLight(result, volume, tile, float3(local) + uvw, weight / total, basis);
    }
#else
    // Diagnostics and receiver guiding need individual probe IDs.
    for (uint i = 0; i < 8; ++i)
    {
#ifdef PROBE_EXACT
        if (!(mask & (1u << i))) continue;
#endif
        uint3 corner = uint3(i,i>>1,i>>2)&1;
        float3 weights = lerp(1-f,f,float3(corner));
        float weight = weights.x*weights.y*weights.z;
#if defined(PROBE_METRICS) || defined(PROBE_RECEIVER)
        weight *= (i & 1) ? visibility.highX[i >> 1] : visibility.lowX[i >> 1];
#endif
        if (weight <= 0) continue;
        result.valid += weight;
#if defined(PROBE_METRICS) || defined(PROBE_RECEIVER)
        uint index = ProbeCornerID(volume, size, cell, brick, local, corner);
#ifdef PROBE_RECEIVER
        // All corners enter the denominator. AddLevel merges duplicate IDs
        // across grid levels before the guide squares their combined weight.
        if (index == basis.target) result.lighting.x += weight;
#else
        if (index >= display.count) continue;
        float metric;
        if (ProbeMode() == 0)
            metric = asfloat(measurements.Load(index * 4)) / display.scale;
        else
        {
            uint4 record = measurements.Load4(index * 16);
            if (!record.x) continue;
            metric = ProbeMode() == 7 ? float(record.x) / display.scale : asfloat(record[ProbeMode() - 7]);
        }
        if (metric < 0) continue;
        result.lighting.x += metric * weight;
#endif
#else
        float3 target;
        if (volume.samplePositions != ~0u)
        {
            uint id = ProbeCornerID(volume, size, cell, brick, local, corner);
            uint base = volume.samplePositions;
            target = asfloat(uint3(Word(base, 3 * id), Word(base, 3 * id + 1), Word(base, 3 * id + 2)));
        }
        else
        {
            // Unclassified grids have no bricks or relocation.
            float3 pos = float3(cell + corner) * step;
            target = volume.origin + pos.x*volume.axes[0] + pos.y*volume.axes[1] + pos.z*volume.axes[2];
        }
        if (!VisibleCorner(p, target)) continue;
        AddProbeLight(result, volume, tile, float3(local + corner), weight, basis);
#endif
        result.total += weight;
    }
    if (result.total < 1e-6) return (Field)0;
    result.lighting /= result.total;
    result.reflected /= result.total;
#endif
    result.lighting.rgb = max(result.lighting.rgb,0);
    result.lighting.a = saturate(result.lighting.a);
    result.reflected = max(result.reflected,0);
    return result;
}

// Distance to the nearest unrefined cell, in fine intervals. Include cells
// touching an edge or corner so both sides of a shared face get the same fade.
float BrickBlend(GSProbeVolume v, uint brick, float3 f)
{
    uint mask = Word(v.brickNeighbors, brick);
    if (!mask) return 1;
    float3 faceDistance = 3 * min(f, 1 - f);
    // Only the nearest face on each axis can be within one fine interval.
    int3 direction = select(f < .5, int3(-1,-3,-9), int3(1,3,9));
    float nearestSq = 1;
    [unroll] for (uint i = 1; i < 8; ++i)
    {
        int3 axes = int3(i, i >> 1, i >> 2) & 1;
        float3 d = float3(axes) * faceDistance;
        int bit = 13 + dot(axes, direction);
        nearestSq = min(nearestSq, (mask & (1u << bit)) ? dot(d,d) : 1.0);
    }
    return smoothstep(0, 1, sqrt(nearestSq));
}

float AddLevel(inout Field result, Field level, float fraction)
{
    if (!level.total) return 0;
    result.lighting += fraction * level.lighting;
    result.reflected += fraction * level.reflected;
    result.total += fraction * level.total;
    result.valid += fraction * level.valid;
    return fraction;
}

Field SampleVolume(GSProbeVolume volume, float3 gridPosition, float3 p, float3 n, ProbeBasis basis, out float support)
{
    uint3 size = uint3(volume.nx,volume.ny,volume.nz);
    uint3 dims = size-1;
    float3 step = volume.extent/float3(dims);
    float3 surface = gridPosition;
    // Use the same bias across brick boundaries, bounded by the finest spacing.
    if (volume.cells != ~0u)
    {
        float3 spacing = step * float3(volume.dual[0].w,volume.dual[1].w,volume.dual[2].w);
        float divisor = volume.children != ~0u ? 9 : (volume.bricks != ~0u ? 3 : 1);
        p += n * (.065 * min(spacing.x, min(spacing.y, spacing.z)) / divisor);
        gridPosition = ProbeGridPosition(volume,p);
    }
    // On the upper face select the last cell with fraction one.
    float3 x = clamp(gridPosition/step,0,float3(dims));
    float4 plane = 0;
#ifndef PROBE_EXACT
    if (volume.visibility != ~0u && ProbeMode() != 2)
    {
        // Express the world receiver plane in base cell units, including
        // the actual displacement after clamping the bias to the volume.
        float3 projection = float3(dot(n,volume.axes[0]),dot(n,volume.axes[1]),dot(n,volume.axes[2]));
        plane = float4(projection * step, dot(projection, x * step - surface));
    }
#endif
    uint3 cell = min(uint3(x),dims-1);
    float3 f = x-float3(cell);
    uint brick = ~0u;
    if (volume.cells != ~0u) brick = Word(volume.cells, Linear(cell,dims));
    Field s = {};
    uint child = ~0u;
    support = 0;
    if (brick != ~0u)
    {
        float fineWeight = BrickBlend(volume,brick,f);
        if (volume.children != ~0u)
        {
            uint3 sub = min(uint3(3*f),uint3(2));
            child = Word(volume.children, brick*27 + Linear(sub,uint3(3)));
            if (child != ~0u && fineWeight > 0)
            {
                float3 local = 3*f-float3(sub);
                float weight = fineWeight * BrickBlend(volume,child,local);
                Field detail = SampleLevelSH(volume,size,step,p,plane,cell,local,child,sub,9,basis);
                support = AddLevel(s,detail,weight);
                fineWeight -= support;
            }
        }
        if (fineWeight > 0)
        {
            Field fine = SampleLevelSH(volume,size,step,p,plane,cell,f,brick,0,3,basis);
            support += AddLevel(s,fine,fineWeight);
        }
    }
    float remaining = 1 - support;
    if (remaining > 0)
    {
        Field coarse = SampleLevelSH(volume,size,step,p,plane,cell,f,~0u,0,1,basis);
        support += AddLevel(s,coarse,remaining);
    }
    if (ProbeMode()==1 && child!=~0u) s.lighting = float4(.18,1,.52,0);
    else if (ProbeMode()==1) s.lighting = (brick==~0u ? float4(.1,.4,.95,0) : float4(1,.56,.12,0)) *
        (.7+.3*float((cell.x+cell.y+cell.z)&1));
    else if (ProbeMode()==2) s.lighting = float4(1-s.valid,s.valid,.05,0);
    else if (ProbeMode()==3) s.lighting = float4(1-saturate(s.total),saturate(s.total),.05,0);
    return s;
}

#if !defined(PROBE_METRICS) && !defined(PROBE_RECEIVER)

// Restore the feathered light in proportion to the coverage still missing
// from lower priorities. Local lighting already includes support.
struct VolumeBlend { float4 lighting; float4 edgeRemainder; float remaining; };

void BlendVolume(inout VolumeBlend blend, float4 local, float support, float weight)
{
    support = saturate(support);
    blend.edgeRemainder = (1-support) * blend.edgeRemainder + blend.remaining * (1-weight) * local;
    blend.lighting += blend.remaining * weight * local;
    blend.remaining *= 1-weight*support;
}

// Positive alpha selects the uncovered sky, negative alpha attenuates sky reflections.
float4 EvaluateProbeField(float3 p, float3 n, ProbeBasis basis, float4 material,
                          float metallic, float visibility, out float2 irradiance, float3 offset = float3(0))
{
    irradiance = 0;
    // Front-to-back priority. Feather only where a lower-priority field
    // covers the same point. Outside overlaps preserve the full local signal.
    VolumeBlend diffuse = {}, mirror = {};
    diffuse.remaining = 1;
    mirror.remaining = kNormalizeReflections ? 1 : 0;
    bool covered = false;
    bool diagnostic = ProbeMode() >= 1 && ProbeMode() <= 3;
    for (uint i = 0; i < globalParams.probeVolumes.count; ++i)
    {
        GSProbeVolume v = GSLoad<GSProbeVolume>(volumes, globalParams.probeVolumes.offset + i);
        float3 gridPosition = ProbeGridPosition(v,p);
        float3 edge = min(gridPosition,v.extent-gridPosition);
        if (any(edge < 0)) continue;
        float support;
        // Keep volume selection and feathering at the real receiver.
        Field local = SampleVolume(v,ProbeGridPosition(v,p + offset),p + offset,n,basis,support);
        if (support <= 0 && !diagnostic) continue;
        covered = true;
        float weight = 1;
        if (!diagnostic && v.blendDistance > 0 && i+1 < globalParams.probeVolumes.count)
        {
            float3 distance = edge * float3(v.dual[0].w,v.dual[1].w,v.dual[2].w);
            weight = smoothstep(0,v.blendDistance,min(distance.x,min(distance.y,distance.z)));
        }
        BlendVolume(diffuse, local.lighting, diagnostic ? 1 : support, weight);
        if (kNormalizeReflections)
        {
            // Only the mirror ratio fades over the outer half cell. A lower
            // priority field can still contribute after diffuse is fully covered.
            float3 cellsToEdge = edge * (float3(v.nx, v.ny, v.nz) - 1) / v.extent;
            float fade = saturate(2 * min(cellsToEdge.x, min(cellsToEdge.y, cellsToEdge.z)));
            BlendVolume(mirror, float4(local.reflected, support) * fade, support * fade, weight);
        }
        if (diffuse.remaining <= 0 && mirror.remaining <= 0) break;
    }
    if (covered)
    {
        if (kNormalizeReflections)
        {
            float4 live = mirror.lighting + mirror.edgeRemainder;
            float luma = dot(live.rgb, float3(.2126, .7152, .0722));
            irradiance = float2(min(65504.f, luma / max(live.a, 1e-6f)), saturate(live.a));
        }
        float4 lighting = diffuse.lighting + diffuse.edgeRemainder;
        if (ProbeMode() == 6)
            return float4(float3(1 - lighting.a), 1);
        float3 rgb = lighting.rgb;
        if (ProbeMode() == 5) rgb *= material.rgb * (1 - metallic);
        if (ProbeMode() == 4 || ProbeMode() == 5)
        {
            rgb *= exp2(globalParams.dbgProbeEV);
            rgb = pow(rgb / (1 + rgb), 1.0/2.2);
        }
        return float4(min(65504, visibility * rgb), -lighting.a);
    }
    return ProbeMode() == 6 ? float4(1) : float4(0, 0, 0, visibility);
}

#ifdef FOG_PROBES
float3 EvaluateProbeFog(float3 p, float3 cameraRay, float g, float3 sky)
{
    ProbeBasis basis = {};
    SHEvalBasis9(cameraRay, basis.diffuse);
    // ProbeBake stores the cosine/pi convolution (1, 2/3, 1/4).
    // Replace it with the first three HG bands (1, g, g^2).
    [unroll] for (uint k = 1; k < 9; ++k)
        basis.diffuse[k] *= k < 4 ? 1.5f*g : 4.f*g*g;
    // A volume has no receiver plane or normal bias. Covered probes already
    // include the sky, mesh emission and surface bounces. Analytic NEE stays separate.
    float2 unused;
    float4 value = EvaluateProbeField(p, float3(0), basis, float4(0), 0, 1, unused);
    return value.a > 0 ? sky : value.rgb;
}
#else
float4 EvaluateProbeSurface(float3 p, float3 n, float3 mirrorDirection, float4 material,
                            float metallic, float visibility, out float2 irradiance, float3 offset = float3(0))
{
    ProbeBasis basis = {};
    SHEvalBasis9(n, basis.diffuse);
    if (kNormalizeReflections || ProbeOcclusion())
    {
        SHEvalBasis9(mirrorDirection, basis.mirror);
        if (ProbeOcclusion())
            basis.skyBands = SkyBandWeights(material.a);
    }
    return EvaluateProbeField(p, n, basis, material, metallic, visibility, irradiance, offset);
}
#endif
#endif
