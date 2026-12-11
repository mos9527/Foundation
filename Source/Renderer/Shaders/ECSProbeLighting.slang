import ICommon;
import IFlags;
import IGPUScene;
import IMath;
import IScreenSpace;

uniform UBO globalParams;
ByteAddressBuffer volumes;
ByteAddressBuffer probes;
Texture2D<float4> RT0;
Texture2D<float4> RT1;
Texture2D<float> depth;
Texture2D<float> ao;
RWTexture2D<float4> ambient;

#include "ProbeSH.h"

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
void SkyBasis(float3 reflection, float r, out float basis[9])
{
    SHEvalBasis9(reflection, basis);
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
struct Field { float4 lighting; float total; float valid; };

// An unobstructed stencil retains at least the facing weight floor. Below it,
// a nearly blocked or invalid stencil hands its missing weight to its parent.
static const float kMinProbeWeight = .02;

Field SampleLevelSH(GSProbeVolume volume, uint3 size, float3 step, float3 p, float3 n,
                    uint3 cell, float3 f, uint brick, float3 subOrigin, float scale, float skyBasis[9])
{
    bool fine = brick != ~0u;
    float3 sub = f * 3;
    uint3 base = min(uint3(sub), uint3(2));
    if (fine) f = sub - float3(base);
    float basis[9];
    if (display.mode == kReflectionIrradiance)
    {
        [unroll] for (uint k = 0; k < 9; ++k) basis[k] = skyBasis[k];
    }
    else SHEvalBasis9(n, basis);
    // CommitProbes uploads the whole visibility array in one contiguous allocation.
    uint64_t visibilityBase = volume.visibility != ~0u ? GSResolveElementAddress<uint>(spatial, volume.visibility) : 0;
    Field result = {};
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
            if (range <= 0) continue;
            result.valid += weight;
            float3 offset = asfloat(uint3(record[0], record[1], record[2]));
            float3 q = float3(cell)+(fine ? subOrigin + float3(base+corner)/scale : float3(corner));
            float3 origin = ProbeWorldPosition(volume,(q+.5)*step) + offset;
            float3 delta = origin-p;
            float3 faceSpacing = step * float3(volume.dual[0].w,volume.dual[1].w,volume.dual[2].w);
            float spacing = min(faceSpacing.x,min(faceSpacing.y,faceSpacing.z))/scale;
            float facing = saturate(.5+.5*dot(delta,n)/max(length(delta),1e-5));
            float3 ray = p+n*(.065*spacing)-origin;
            weight *= lerp(kMinProbeWeight,1,facing*facing)*Visibility(record,origin,ray,length(ray),range);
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
        PackedSH sh = GSLoad<PackedSH>(probes, volume.probes.offset+index);
        result.lighting.rgb += EvaluateProbeSH(sh, basis)*weight;
        if (display.specularOcclusion && volume.skyVisibility != ~0u)
            result.lighting.a += (1 - ProbeSkyVisibility(volume.skyVisibility + 5*index, skyBasis)) * weight;
#endif
        result.total += weight;
    }
    result.lighting.rgb = max(result.lighting.rgb,0);
    result.lighting.a = clamp(result.lighting.a,0,result.total);
    result.lighting /= max(result.total,kMinProbeWeight);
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
    result.total += used * level.total;
    result.valid += used * level.valid;
    return used;
}

float4 SampleVolume(GSProbeVolume volume, float3 gridPosition, float3 p, float3 n, float skyBasis[9], out float support)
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
                Field detail = SampleLevelSH(volume,size,step,p,n,cell,local,child,float3(sub)/3,9,skyBasis);
                support = AddLevel(s,detail,weight);
                fineWeight -= support;
            }
        }
        if (fineWeight > 0)
        {
            Field fine = SampleLevelSH(volume,size,step,p,n,cell,f,brick,0,3,skyBasis);
            support += AddLevel(s,fine,fineWeight);
        }
    }
    float remaining = 1 - support;
    if (remaining > 0)
    {
        Field coarse = SampleLevelSH(volume,size,step,p,n,cell,f,~0u,0,1,skyBasis);
        s.lighting += remaining * coarse.lighting;
        s.total += remaining * coarse.total;
        s.valid += remaining * coarse.valid;
        support += remaining * saturate(coarse.total / kMinProbeWeight);
    }
    if (display.mode==1 && child!=~0u) return float4(.18,1,.52,0);
    if (display.mode==1) return (brick==~0u ? float4(.1,.4,.95,0) : float4(1,.56,.12,0)) *
        (.7+.3*float((cell.x+cell.y+cell.z)&1));
    if (display.mode==2) return float4(1-s.valid,s.valid,.05,0);
    if (display.mode==3) return float4(1-saturate(s.total),saturate(s.total),.05,0);
    return s.lighting;
}

#ifndef PROBE_METRICS
import IGTAOUpsample;
#include "IRasterGrid.slang"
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

// See RasterAmbient.h for the signed alpha convention.
float4 EvaluateProbePixel(uint2 pixel, uint2 extent, float z, float visibility)
{
    if (z > EPS)
    {
        float3 p = ReconstructScreenPosition(pixel, z, float2(extent), globalParams.inverseViewProj);
        float4 surface = RT1[pixel];
        float3 n = unpackUnitOctahedralSnorm(surface.xy * 2 - 1);
        float skyBasis[9] = {};
        if (display.mode == kReflectionIrradiance)
            SHEvalBasis9(reflect(-SurfaceToCamera(globalParams, p), n), skyBasis);
        else if (display.specularOcclusion)
            SkyBasis(reflect(-SurfaceToCamera(globalParams, p), n), RT0[pixel].a, skyBasis);
        // Front-to-back priority. Feather only where a lower-priority field
        // covers the same point. Outside overlaps preserve the full local signal.
        float4 lighting = 0, edgeRemainder = 0;
        float remaining = 1;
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
            float4 local = SampleVolume(v,gridPosition,p,n,skyBasis,support);
            if (support <= 0 && !diagnostic) continue;
            if (display.mode == kReflectionIrradiance)
            {
                // Fade unreliable ratios at the outer edge over half a lattice cell.
                float3 cellsToEdge = edge * float3(v.nx, v.ny, v.nz) / v.extent;
                float edgeSupport = saturate(2 * min(cellsToEdge.x, min(cellsToEdge.y, cellsToEdge.z)));
                local = float4(local.rgb, support) * edgeSupport;
                support *= edgeSupport;
            }
            float weight = 1;
            if (!diagnostic && v.blendDistance > 0 && i+1 < globalParams.probeVolumes.count)
            {
                edge *= float3(v.dual[0].w,v.dual[1].w,v.dual[2].w);
                weight = smoothstep(0,v.blendDistance,min(edge.x,min(edge.y,edge.z)));
            }
            // Restore the feathered light in proportion to the coverage still
            // missing from lower priorities. Local lighting already includes support.
            support = diagnostic ? 1 : saturate(support);
            edgeRemainder = (1-support) * edgeRemainder + remaining * (1-weight) * local;
            lighting += remaining * weight * local;
            remaining *= 1-weight*support;
            if (remaining <= 0) break;
        }
        if (covered)
        {
            lighting += edgeRemainder;
            if (display.mode == kReflectionIrradiance)
            {
                float luma = dot(lighting.rgb, float3(.2126, .7152, .0722));
                return float4(min(65504.f, luma / max(lighting.a, 1e-6f)), 0, 0, saturate(lighting.a));
            }
            if (display.mode == 6)
                return float4(float3(1 - lighting.a), 1);
            float3 rgb = lighting.rgb;
            if (display.mode == 5) rgb *= RT0[pixel].rgb * (1 - surface.z);
            if (display.mode == 4 || display.mode == 5) rgb = pow(rgb / (1 + rgb), 1.0/2.2);
            return float4(min(65504, visibility * rgb), -lighting.a);
        }
    }
    if (display.mode == kReflectionIrradiance) return 0;
    return display.mode == 6 ? float4(1) : float4(0, 0, 0, visibility);
}

#ifndef PROBE_RECONSTRUCT
[shader("compute")]
[numthreads(8,8,1)]
void main(uint2 tap : SV_DispatchThreadID)
{
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    uint2 size = extent;
    if (aoMode == kProbeReducedGather)
        ambient.GetDimensions(size.x, size.y);
    if (any(tap >= size)) return;
    uint2 pixel = aoMode == kProbeReducedGather ? RasterSamplePixel(tap, extent, size) : tap;
    float z = depth[pixel];
    ambient[tap] = EvaluateProbePixel(pixel, extent, z, ProbeAmbientVisibility(pixel, extent, z));
}
#endif
#endif
