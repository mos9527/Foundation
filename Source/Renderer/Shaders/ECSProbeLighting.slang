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
struct ProbeDisplay { uint mode; };
[[vk::push_constant]] ProbeDisplay display;
#ifdef PROBE_EXACT
RaytracingAccelerationStructure probeTLAS;
#endif

uint Word(uint i) { return GSLoad<uint>(spatial, i); }
uint Linear(uint3 p, uint3 n) { return p.x+n.x*(p.y+n.y*p.z); }

float2 Moment(uint start, int2 ij)
{
    // Reflect the bilinear taps over the octahedron's folded edges.
    if (ij.x < 0 || ij.x >= 8) ij = int2(clamp(ij.x,0,7),7-ij.y);
    if (ij.y < 0 || ij.y >= 8) ij = int2(7-ij.x,clamp(ij.y,0,7));
    uint pair = Word(start + uint(ij.x+8*ij.y));
    return float2(pair & 65535u, pair >> 16) / 65535.0;
}

float Visibility(uint start, float3 origin, float3 ray, float dist, float range)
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
    float2 m = lerp(lerp(Moment(start,ij),Moment(start,ij+int2(1,0)),f.x),
                    lerp(Moment(start,ij+int2(0,1)),Moment(start,ij+1),f.x),f.y);
    float delta = max(0, dist/range - m.x - .002);
    float variance = max(.00001, m.y - m.x*m.x);
    float v = variance / (variance + delta*delta);
    return v*v*v;
#endif
}

struct Field { float3 rgb; float total; float valid; };
Field SampleLevelSH(GSProbeVolume volume, uint3 size, float3 step, float3 p, float3 n,
                    uint3 cell, float3 f, uint brick)
{
    bool fine = brick != ~0u;
    float3 sub = f * 3;
    uint3 base = min(uint3(sub), uint3(2));
    if (fine) f = sub - float3(base);
    float basis[9];
    SHEvalBasis9(n, basis);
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
            uint start = volume.visibility + index*68;
            float range = asfloat(Word(start+3));
            if (range <= 0) continue;
            result.valid += weight;
            float3 offset = asfloat(uint3(Word(start),Word(start+1),Word(start+2)));
            float3 q = float3(cell)+(fine ? float3(base+corner)/3 : float3(corner));
            float3 origin = volume.lower + (q+.5)*step + offset;
            float3 delta = origin-p;
            float spacing = min(step.x,min(step.y,step.z))/(fine ? 3 : 1);
            float facing = saturate(.5+.5*dot(delta,n)/max(length(delta),1e-5));
            float3 ray = p+n*(.065*spacing)-origin;
            weight *= (.02+.98*facing*facing)*Visibility(start+4,origin,ray,length(ray),range);
            if (weight < 1e-6) continue;
        }
        else result.valid += weight;
        PackedSH sh = GSLoad<PackedSH>(probes, volume.probes.offset+index);
        result.rgb += EvaluateProbeSH(sh, basis)*weight;
        result.total += weight;
    }
    result.rgb = max(result.rgb/max(result.total,1e-6),0);
    return result;
}

float3 SampleVolume(GSProbeVolume volume, float3 p, float3 n)
{
    uint3 size = uint3(volume.nx,volume.ny,volume.nz);
    float3 step = (volume.upper-volume.lower)/float3(size);
    float3 x = clamp((p-volume.lower)/step-.5,0,float3(size-1));
    uint3 cell = min(uint3(x),size-2);
    float3 f = x-float3(cell);
    uint brick = ~0u;
    uint3 dims = size-1;
    if (volume.cells != ~0u) brick = Word(volume.cells+Linear(cell,dims));
    Field s = SampleLevelSH(volume,size,step,p,n,cell,f,brick);
    if (brick != ~0u)
    {
        // Blend at a coarse/fine interface only. Fine neighbors share all 16 face samples.
        float blend = 1;
        [unroll] for (uint axis=0;axis<3;axis++)
        {
            uint3 a = cell;
            if (cell[axis]>0 && f[axis]<1.0/3)
            {
                a[axis]--;
                if (Word(volume.cells+Linear(a,dims))==~0u) blend=min(blend,3*f[axis]);
            }
            a=cell;
            if (cell[axis]+1<dims[axis] && f[axis]>2.0/3)
            {
                a[axis]++;
                if (Word(volume.cells+Linear(a,dims))==~0u) blend=min(blend,3*(1-f[axis]));
            }
        }
        if (s.total<1e-5) blend=0;
        if (blend<1)
        {
            Field coarse=SampleLevelSH(volume,size,step,p,n,cell,f,~0u);
            if (coarse.total>1e-5) s.rgb=lerp(coarse.rgb,s.rgb,smoothstep(0,1,blend));
        }
    }
    if (display.mode==1) return (brick==~0u ? float3(.1,.4,.95) : float3(1,.56,.12)) *
        (.7+.3*float((cell.x+cell.y+cell.z)&1));
    if (display.mode==2) return float3(1-s.valid,s.valid,.05);
    if (display.mode==3) return float3(1-saturate(s.total),saturate(s.total),.05);
    return s.rgb;
}

// RGB is preconvolved local irradiance / pi. Alpha carries the uncovered environment weight.
[shader("compute")]
[numthreads(8,8,1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    if (any(pixel >= extent)) return;
    float z = depth[pixel];
    float visibility = display.mode ? 1 : ao[pixel];
    if (z > EPS)
    {
        float3 p = ReconstructScreenPosition(pixel, z, float2(extent), globalParams.inverseViewProj);
        float4 surface = RT1[pixel];
        float3 n = unpackUnitOctahedralSnorm(surface.xy * 2 - 1);
        for (uint i = 0; i < globalParams.probeVolumes.count; ++i)
        {
            GSProbeVolume v = GSLoad<GSProbeVolume>(volumes, globalParams.probeVolumes.offset + i);
            if (all(p >= v.lower) && all(p <= v.upper))
            {
                float3 rgb = SampleVolume(v, p, n);
                // Match the diffuse material factor in ECSLighting, without realtime AO or fallback sky.
                if (display.mode == 5) rgb *= RT0[pixel].rgb * (1 - surface.z);
                if (display.mode == 4 || display.mode == 5) rgb = pow(rgb / (1 + rgb), 1.0/2.2);
                ambient[pixel] = float4(min(65504, visibility * rgb), 0);
                return;
            }
        }
    }
    ambient[pixel] = float4(0, 0, 0, visibility);
}
