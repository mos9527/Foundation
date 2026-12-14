import ICommon;
import IFlags;
import IGPUScene;
import IMath;
#include "CameraProjection.h"
#include "ProbeSH.h"
#include "ProbeHeat.h"
#include "DisplayColor.h"

uniform UBO globalParams;
Texture2D<float> sceneDepth;
ByteAddressBuffer volumes;
ByteAddressBuffer spatial;
struct Settings { float2 extent; float radius; float row; };
[[vk::push_constant]] Settings pc;

struct Vertex
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    nointerpolation uint index : TEXCOORD1;
    nointerpolation float metric : TEXCOORD3;
    nointerpolation float3 facing : TEXCOORD2;
};

[shader("vertex")]
Vertex vertMain(uint id : SV_VertexID, float3 center : POSITION, uint index : TEXCOORD0, float metric : TEXCOORD1)
{
    static const float2 corners[6] = {float2(-1,1),float2(1,1),float2(-1,-1),
                                      float2(-1,-1),float2(1,1),float2(1,-1)};
    float3 p = mul(globalParams.view, float4(center, 1)).xyz;
    Vertex v = {};
    v.uv = corners[id];
    v.index = index;
    v.metric = metric;
    v.facing = globalParams.cameraProjection == uint(CameraProjection::Orthographic)
        ? float3(0,0,1) : normalize(-p);
    if (IsMatrixProjection(globalParams.cameraProjection))
    {
        v.position = mul(globalParams.proj, float4(p, 1));
        v.position.xy -= globalParams.rasterJitterNDC * v.position.w;
    }
    else
    {
        float d = max(length(p), 1e-6);
        float2 ndc = ProjectLensDirection(p/d, globalParams.cameraProjection,
                                          globalParams.cameraTanHalfFov, pc.extent.x / pc.extent.y);
        v.position = float4(ndc * d, globalParams.zNear, d);
    }
    v.position.xy += v.uv * (2 * pc.radius / pc.extent) * v.position.w;
    return v;
}

[shader("fragment")]
float4 fragMain(Vertex v) : SV_Target
{
    float r2 = dot(v.uv, v.uv);
    if (r2 > 1) discard;
    float2 pixel = v.position.xy + globalParams.rasterJitterNDC * float2(.5,-.5) * pc.extent;
    float depth = sceneDepth.Load(int3(clamp(pixel, 0, pc.extent-1), 0));
    bool invalid = v.index == ~0u;
    bool moved = !invalid && (v.index & 0x80000000u) != 0;
    // Keep invalid probes visible inside geometry, where they are most useful.
    bool hidden = depth > v.position.z;
    if (hidden && !invalid) discard;
    float3 rgb = float3(1,.055,.045);
    if (!invalid && v.metric >= -1) rgb = ProbeHeat(v.metric);
    else if (!invalid)
    {
        float3 up = abs(v.facing.y) < .999 ? float3(0,1,0) : float3(0,0,1);
        float3 right = normalize(cross(up, v.facing));
        float3 n = v.uv.x * right + v.uv.y * cross(v.facing, right) + sqrt(1-r2) * v.facing;
        float basis[9];
        SHEvalBasis9(mul(globalParams.inverseView, float4(n, 0)).xyz, basis);
        // The Editor publishes one active field. Its resolved SH changes with sky and sun relighting.
        if (uint(pc.row) >= globalParams.probeVolumes.count) discard;
        GSProbeVolume volume = GSLoad<GSProbeVolume>(volumes, globalParams.probeVolumes.offset + uint(pc.row));
        uint index = v.index & 0x7fffffffu;
        if (index >= volume.probes.count) discard;
        uint address = GSLoad<uint>(spatial, volume.probes.offset + index);
        if (address == ~0u) discard;
        uint3 texel = uint3(address, address >> 2, address >> 4) & 3;
        ProbeSH sh = SampleProbeSH(volume, address >> 6, float3(texel));
        float3 value = max(EvaluateProbeSH(sh, basis), 0);
        rgb = pow(value / (1 + value), 1.0/2.2);
    }
    float edge = (1 - sqrt(r2)) * pc.radius;
    float3 rim = invalid ? float3(.4,0,0) : moved ? float3(1,.8,.18) : float3(.56,.68,.77);
    rgb = lerp(rim, rgb, saturate(edge - (moved ? 1.5 : .5)));
    return float4(DisplaySRGB(rgb), saturate(edge) * (hidden ? .4 : 1));
}
