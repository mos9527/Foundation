import ICommon;
import IFlags;
import IGPUScene;
import IMath;
import IScreenSpace;

uniform UBO globalParams;
ByteAddressBuffer volumes;
Texture2D<float4> RT0;
Texture2D<float4> RT1;
Texture2D<float> depth;
Texture2D<float> ao;
RWTexture2D<float4> ambient;
#ifdef PROBE_REFLECTIONS
RWTexture2D<float2> reflection;
static const bool kNormalizeReflections = true;
#else
static const bool kNormalizeReflections = false;
#endif

#ifndef PROBE_METRICS
#include "ProbeSH.h"
#endif

ByteAddressBuffer spatial;
#ifdef PROBE_METRICS
ByteAddressBuffer measurements;
struct ProbeDisplay { uint mode; uint row; uint count; float scale; };
#else
struct ProbeDisplay { uint mode; uint specularOcclusion; };
#endif
[[vk::push_constant]] ProbeDisplay display;
#ifdef PROBE_EXACT
RaytracingAccelerationStructure probeTLAS;
#endif

uint Word(uint i) { return GSLoad<uint>(spatial, i); }
uint Linear(uint3 p, uint3 n) { return p.x+n.x*(p.y+n.y*p.z); }

float3 ProbeGridPosition(GSProbeVolume v, float3 world)
{
    float3 d = world - v.origin;
    return float3(dot(v.dual[0].xyz,d),dot(v.dual[1].xyz,d),dot(v.dual[2].xyz,d));
}

float3 ProbeWorldPosition(GSProbeVolume v, float3 local)
{
    return v.origin + local.x*v.axes[0] + local.y*v.axes[1] + local.z*v.axes[2];
}

typedef Ptr<uint, Access.Read, AddressSpace.Device> ProbeWords;

float2 Moment(ProbeWords record, int2 ij)
{
    // Reflect the bilinear taps over the octahedron's folded edges.
    if (ij.x < 0 || ij.x >= 8) ij = int2(clamp(ij.x,0,7),7-ij.y);
    if (ij.y < 0 || ij.y >= 8) ij = int2(7-ij.x,clamp(ij.y,0,7));
    uint pair = record[4 + uint(ij.x+8*ij.y)];
    return float2(pair & 65535u, pair >> 16) / 65535.0;
}

float Visibility(ProbeWords record, float3 origin, float3 ray, float dist, float range)
{
    if (dist < 1e-5f) return 1;
#ifdef PROBE_EXACT
    RayDesc r;
    r.Origin = origin;
    r.Direction = ray / dist;
    r.TMin = 1e-6f;
    r.TMax = dist;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
    q.TraceRayInline(probeTLAS, RAY_FLAG_NONE, uint(GSRayMask::Mesh), r);
    while(q.Proceed()) {}
    return q.CommittedStatus()==COMMITTED_TRIANGLE_HIT ? 0 : 1;
#else
    float2 uv = packUnitOctahedralSnorm(ray / dist)*4+3.5;
    int2 ij = int2(floor(uv));
    float2 f = frac(uv);
    float2 m = lerp(lerp(Moment(record,ij),Moment(record,ij+int2(1,0)),f.x),
                    lerp(Moment(record,ij+int2(0,1)),Moment(record,ij+1),f.x),f.y);
    float delta = max(0, dist/range - m.x - .002);
    float variance = max(.00001, m.y - m.x*m.x);
    float v = variance / (variance + delta*delta);
    return v*v*v;
#endif
}

// Project the isotropic GGX environment prefilter (N=V=R) onto the L1 and L2
// zonal bands. Rational fits to E[P_l(NoL)] for GGX half vectors weighted
// by max(NoL,0), alpha = r^2. Max absolute band error < .001 on [0,1].
// The DC band stays unchanged, so a fully open sky stays open at any roughness.
void FilterSkyBasis(float r, inout float basis[9])
{
    float2 bands = 1 - r*r*r * (float2(1.51518, 4.08219) - r * float2(.59918, 1.63077)) /
        (1 + r * (float2(-1.16858, -1.43967) + r * float2(2.91770, 3.71057)));
    [unroll] for (uint j = 1; j < 9; ++j)
        basis[j] *= j < 4 ? bands.x : bands.y;
}

float ProbeSkyVisibility(uint start, float basis[9])
{
    // All five words belong to one contiguous GPUScene allocation.
    uint64_t address = GSResolveElementAddress<uint>(spatial, start);
    Ptr<uint, Access.Read, AddressSpace.Device> words = Ptr<uint, Access.Read, AddressSpace.Device>(address);
    float sum = 0;
    [unroll] for (uint j = 0; j < 4; ++j)
    {
        uint pair = words[j];
        sum += dot(f16tof32(uint2(pair & 65535u, pair >> 16)), float2(basis[2*j], basis[2*j+1]));
    }
    return sum + f16tof32(words[4] & 65535u) * basis[8];
}

// Interpolate sky occlusion with the same valid probes, edge transitions and
// volume priorities as diffuse irradiance. Non-PRT fields contribute zero occlusion.
struct ProbeBasis { float diffuse[9]; float sky[9]; float mirror[9]; };
struct Field { float4 lighting; float3 reflected; float total; float valid; };

// An unobstructed stencil retains at least the facing weight floor. Below it,
// a nearly blocked or invalid stencil hands its missing weight to its parent.
static const float kMinProbeWeight = .02;

#ifndef PROBE_METRICS
void AddProbeLight(inout Field result, GSProbeVolume volume, uint tile, float3 uv, float weight, ProbeBasis basis)
{
    ProbeSH sh = SampleProbeSH(volume, tile, uv);
    result.lighting.rgb += EvaluateProbeSH(sh, basis.diffuse) * weight;
    if (kNormalizeReflections)
        result.reflected += EvaluateProbeSH(sh, basis.mirror) * weight;
}
#endif

Field SampleLevelSH(GSProbeVolume volume, uint3 size, float3 step, float3 p, float3 n,
                    uint3 cell, float3 f, uint brick, float3 subOrigin, float scale, ProbeBasis basis)
{
    bool fine = brick != ~0u;
    float3 sub = f * 3;
    uint3 base = min(uint3(sub), uint3(2));
    if (fine) f = sub - float3(base);
    // CommitProbes uploads the whole visibility array in one contiguous allocation.
    uint64_t visibilityBase = volume.visibility != ~0u ? GSResolveElementAddress<uint>(spatial, volume.visibility) : 0;
    Field result = {};
#ifndef PROBE_METRICS
    uint3 coarse = (size + 1) / 3;
    uint tile = volume.atlasBase + (fine ? coarse.x * coarse.y * coarse.z + brick : Linear(cell / 3, coarse));
    float3 local = float3(fine ? base : cell % 3);
    float3 centroid = 0;
    float weights[8] = {};
    bool blocked = false;
    if (volume.visibility == ~0u && (!display.specularOcclusion || volume.skyVisibility == ~0u))
    {
        result.total = result.valid = 1;
        AddProbeLight(result, volume, tile, local + f, 1, basis);
        result.lighting.rgb = max(result.lighting.rgb, 0);
        result.reflected = max(result.reflected, 0);
        return result;
    }
#endif
    for (uint i=0;i<8;i++)
    {
        uint3 corner = uint3(i,i>>1,i>>2)&1;
        float3 w = lerp(1-f,f,float3(corner));
        float weight = w.x*w.y*w.z;
        if (weight <= 0) continue;
        uint index;
        if (fine) index = Word(volume.bricks + brick*64 + Linear(base+corner,uint3(4)));
        else index = Linear(cell+corner,size);
        if (volume.visibility != ~0u)
        {
            ProbeWords record = ProbeWords(visibilityBase + uint64_t(index) * (4 + 64) * sizeof(uint));
            float range = asfloat(record[3]);
            if (range <= 0)
            {
#ifndef PROBE_METRICS
                blocked = true;
#endif
                continue;
            }
            result.valid += weight;
            float3 offset = asfloat(uint3(record[0], record[1], record[2]));
            float3 q = float3(cell)+(fine ? subOrigin + float3(base+corner)/scale : float3(corner));
            float3 origin = ProbeWorldPosition(volume,(q+.5)*step) + offset;
            float3 delta = origin-p;
            float3 faceSpacing = step * float3(volume.dual[0].w,volume.dual[1].w,volume.dual[2].w);
            float spacing = min(faceSpacing.x,min(faceSpacing.y,faceSpacing.z))/scale;
            float facing = saturate(.5+.5*dot(delta,n)/max(length(delta),1e-5));
            float3 ray = p+n*(.065*spacing)-origin;
            float visible = Visibility(record,origin,ray,length(ray),range);
#ifndef PROBE_METRICS
            blocked = blocked || visible < kMinProbeWeight;
#endif
            weight *= lerp(kMinProbeWeight,1,facing*facing)*visible;
            if (weight <= 0) continue;
        }
        else result.valid += weight;
#ifdef PROBE_METRICS
        if (index >= display.count) continue;
        float metric;
        if (display.mode == 0) // Scalar pilot RSE, scaled to twice the training target.
            metric = asfloat(measurements.Load(index * 4)) / display.scale;
        else
        {
            uint4 record = measurements.Load4(index * 16);
            if (!record.x) continue;
            metric = display.mode == 7 ? float(record.x) / display.scale : asfloat(record[display.mode - 7]);
        }
        if (metric < 0) continue;
        result.lighting.x += metric * weight;
#else
        centroid += float3(corner) * weight;
        weights[i] = weight;
        if (display.specularOcclusion && volume.skyVisibility != ~0u)
            result.lighting.a += (1 - ProbeSkyVisibility(volume.skyVisibility + 5*index, basis.sky)) * weight;
#endif
        result.total += weight;
    }
#ifndef PROBE_METRICS
    // Recenter the hardware footprint on the visible probes. When a corner
    // is blocked, a single trilinear sample can reintroduce light through a
    // wall. Interpolate each X pair separately to preserve the exact weights.
#ifdef PROBE_EXACT
    blocked = true;
#endif
    if (blocked)
    {
        for (uint j = 0; j < 8; j += 2)
        {
            float pair = weights[j] + weights[j+1];
            if (pair <= 0) continue;
            float3 uv = float3(weights[j+1] / pair, (j >> 1) & 1, j >> 2);
            AddProbeLight(result, volume, tile, local + uv, pair, basis);
        }
    }
    else if (result.total > 0)
        AddProbeLight(result, volume, tile, local + centroid / result.total, result.total, basis);
#endif
    result.lighting.rgb = max(result.lighting.rgb,0);
    result.lighting.a = clamp(result.lighting.a,0,result.total);
    result.lighting /= max(result.total,kMinProbeWeight);
    result.reflected = max(result.reflected,0) / max(result.total,kMinProbeWeight);
    return result;
}

// Distance to the nearest unrefined cell, in fine intervals. Include cells
// touching an edge or corner so both sides of a shared face get the same fade.
float BrickBlend(GSProbeVolume v, uint3 dims, uint3 cell, float3 f, bool nested)
{
    float3 faceDistance = 3 * min(f, 1 - f);
    int3 direction = select(f < .5, int3(-1), int3(1));
    int3 bounds = int3(nested ? 3 * dims : dims);
    float nearestSq = 1;
    [unroll] for (uint i = 1; i < 8; ++i)
    {
        int3 axes = int3(i, i >> 1, i >> 2) & 1;
        float3 d = float3(axes) * faceDistance;
        float distanceSq = dot(d, d);
        int3 q = int3(cell) + axes * direction;
        if (distanceSq >= nearestSq || any(q < 0) || any(q >= bounds)) continue;
        uint3 p = uint3(q);
        uint brick = Word(v.cells + Linear(nested ? p / 3 : p, dims));
        if (nested && brick != ~0u)
            brick = Word(v.children + brick * 27 + Linear(p % 3, uint3(3)));
        if (brick == ~0u) nearestSq = distanceSq;
    }
    return smoothstep(0, 1, sqrt(nearestSq));
}

float AddLevel(inout Field result, Field level, float fraction)
{
    // SampleLevelSH already discounts lighting when its denominator hits the floor.
    // Only the supported fraction displaces the coarser reconstruction.
    float used = fraction * saturate(level.total / kMinProbeWeight);
    result.lighting += fraction * level.lighting;
    result.reflected += fraction * level.reflected;
    result.total += used * level.total;
    result.valid += used * level.valid;
    return used;
}

Field SampleVolume(GSProbeVolume volume, float3 gridPosition, float3 p, float3 n, ProbeBasis basis, out float support)
{
    uint3 size = uint3(volume.nx,volume.ny,volume.nz);
    float3 step = volume.extent/float3(size);
    float3 x = clamp(gridPosition/step-.5,0,float3(size-1));
    uint3 cell = min(uint3(x),size-2);
    float3 f = x-float3(cell);
    uint brick = ~0u;
    uint3 dims = size-1;
    if (volume.cells != ~0u) brick = Word(volume.cells+Linear(cell,dims));
    Field s = {};
    uint child = ~0u;
    support = 0;
    if (brick != ~0u)
    {
        float fineWeight = BrickBlend(volume,dims,cell,f,false);
        if (volume.children != ~0u)
        {
            uint3 sub = min(uint3(3*f),uint3(2));
            child = Word(volume.children + brick*27 + Linear(sub,uint3(3)));
            if (child != ~0u && fineWeight > 0)
            {
                float3 local = 3*f-float3(sub);
                float weight = fineWeight * BrickBlend(volume,dims,cell*3+sub,local,true);
                Field detail = SampleLevelSH(volume,size,step,p,n,cell,local,child,float3(sub)/3,9,basis);
                support = AddLevel(s,detail,weight);
                fineWeight -= support;
            }
        }
        if (fineWeight > 0)
        {
            Field fine = SampleLevelSH(volume,size,step,p,n,cell,f,brick,0,3,basis);
            support += AddLevel(s,fine,fineWeight);
        }
    }
    float remaining = 1 - support;
    if (remaining > 0)
    {
        Field coarse = SampleLevelSH(volume,size,step,p,n,cell,f,~0u,0,1,basis);
        s.lighting += remaining * coarse.lighting;
        s.reflected += remaining * coarse.reflected;
        s.total += remaining * coarse.total;
        s.valid += remaining * coarse.valid;
        support += remaining * saturate(coarse.total / kMinProbeWeight);
    }
    if (display.mode==1 && child!=~0u) s.lighting = float4(.18,1,.52,0);
    else if (display.mode==1) s.lighting = (brick==~0u ? float4(.1,.4,.95,0) : float4(1,.56,.12,0)) *
        (.7+.3*float((cell.x+cell.y+cell.z)&1));
    else if (display.mode==2) s.lighting = float4(1-s.valid,s.valid,.05,0);
    else if (display.mode==3) s.lighting = float4(1-saturate(s.total),saturate(s.total),.05,0);
    return s;
}

#ifndef PROBE_METRICS
import IGTAOUpsample;
[[SpecializationConstant]] uint aoMode;

float ProbeAmbientVisibility(uint2 pixel, uint2 extent, float z)
{
    if (aoMode == kProbeAOFull)
        return ao[pixel];
    if (aoMode == kProbeAOHalf)
    {
        // Match the R16_UNORM rounding of the standalone upsample.
        return round(UpsampleGTAO(ao, depth, pixel, extent, z) * 65535.0f) / 65535.0f;
    }
    return 1;
}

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

// See RasterAmbient.h for the signed alpha convention. Reflection irradiance excludes AO.
float4 EvaluateProbePixel(uint2 pixel, uint2 extent, float z, float visibility, out float2 irradiance)
{
    irradiance = 0;
    if (z > EPS)
    {
        float3 p = ReconstructScreenPosition(pixel, z, float2(extent), globalParams.inverseViewProj);
        float4 surface = RT1[pixel];
        float3 n = unpackUnitOctahedralSnorm(surface.xy * 2 - 1);
        ProbeBasis basis = {};
        SHEvalBasis9(n, basis.diffuse);
        if (kNormalizeReflections || display.specularOcclusion)
        {
            SHEvalBasis9(reflect(-SurfaceToCamera(globalParams, p), n), basis.mirror);
            if (display.specularOcclusion)
            {
                basis.sky = basis.mirror;
                FilterSkyBasis(RT0[pixel].a, basis.sky);
            }
        }
        // Front-to-back priority. Feather only where a lower-priority field
        // covers the same point. Outside overlaps preserve the full local signal.
        VolumeBlend diffuse = {}, mirror = {};
        diffuse.remaining = 1;
        mirror.remaining = kNormalizeReflections ? 1 : 0;
        bool covered = false;
        bool diagnostic = display.mode >= 1 && display.mode <= 3;
        for (uint i = 0; i < globalParams.probeVolumes.count; ++i)
        {
            GSProbeVolume v = GSLoad<GSProbeVolume>(volumes, globalParams.probeVolumes.offset + i);
            float3 gridPosition = ProbeGridPosition(v,p);
            float3 edge = min(gridPosition,v.extent-gridPosition);
            if (any(edge < 0)) continue;
            covered = true;
            float support;
            Field local = SampleVolume(v,gridPosition,p,n,basis,support);
            if (support <= 0 && !diagnostic) continue;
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
                float3 cellsToEdge = edge * float3(v.nx, v.ny, v.nz) / v.extent;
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
            if (display.mode == 6)
                return float4(float3(1 - lighting.a), 1);
            float3 rgb = lighting.rgb;
            if (display.mode == 5) rgb *= RT0[pixel].rgb * (1 - surface.z);
            if (display.mode == 4 || display.mode == 5) rgb = pow(rgb / (1 + rgb), 1.0/2.2);
            return float4(min(65504, visibility * rgb), -lighting.a);
        }
    }
    return display.mode == 6 ? float4(1) : float4(0, 0, 0, visibility);
}

[shader("compute")]
[numthreads(8,8,1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    if (any(pixel >= extent)) return;
    float z = depth[pixel];
    float2 irradiance;
    ambient[pixel] = EvaluateProbePixel(pixel, extent, z, ProbeAmbientVisibility(pixel, extent, z), irradiance);
#ifdef PROBE_REFLECTIONS
    reflection[pixel] = irradiance;
#endif
}
#endif
