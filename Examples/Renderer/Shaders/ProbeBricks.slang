import ICommon;

uniform UBO globalParams;
StructuredBuffer<float4> vertices;
Texture2D<float> sceneDepth;

struct Push
{
    float4 color;
    float2 depthScale;
    float cut;
    uint first;
};
[[vk::push_constant]] Push pc;

struct VertexOutput
{
    float4 position : SV_Position;
    float gridZ : TEXCOORD0;
    noperspective float2 edge : TEXCOORD1;
};

[shader("vertex")]
VertexOutput vertMain(uint id : SV_VertexID, uint line : SV_InstanceID)
{
    float4 a = vertices[pc.first + line * 2];
    float4 b = vertices[pc.first + line * 2 + 1];
    a.xyz = mul(globalParams.view, float4(a.xyz, 1)).xyz;
    b.xyz = mul(globalParams.view, float4(b.xyz, 1)).xyz;

    // Clip before expanding in screen space so orbiting inside a tile is safe.
    float nearZ = -globalParams.zNear;
    VertexOutput result = {};
    if (min(a.z, b.z) > nearZ)
    {
        result.position = float4(0, 0, -1, 1);
        return result;
    }
    if (a.z > nearZ) a = lerp(a, b, (nearZ - a.z) / (b.z - a.z));
    if (b.z > nearZ) b = lerp(b, a, (nearZ - b.z) / (a.z - b.z));
    float4 p = mul(globalParams.proj, float4(a.xyz, 1));
    float4 q = mul(globalParams.proj, float4(b.xyz, 1));
    // Outlines are drawn after TAA. Keep them fixed while the depth samples move.
    p.xy -= globalParams.rasterJitterNDC * p.w;
    q.xy -= globalParams.rasterJitterNDC * q.w;
    float2 viewport = float2(globalParams.fbWidth, globalParams.fbHeight) / pc.depthScale;
    float2 delta = (q.xy / q.w - p.xy / p.w) * viewport;
    float2 normal = float2(-delta.y, delta.x) * rsqrt(max(dot(delta, delta), 1e-8));

    static const uint corners[] = {0, 1, 2, 2, 1, 3};
    uint corner = corners[id];
    float radius = .5 + .5 * clamp(viewport.y / 900, 1, 2);
    result.edge = float2((corner & 2) ? radius : -radius, radius);
    result.position = (corner & 1) ? q : p;
    result.position.xy += normal * (2 * result.edge.x / viewport) * result.position.w;
    result.gridZ = (corner & 1) ? b.w : a.w;
    return result;
}

[shader("fragment")]
float4 fragMain(VertexOutput input) : SV_Target
{
    float2 extent = float2(globalParams.fbWidth, globalParams.fbHeight);
    float2 jitter = globalParams.rasterJitterNDC * float2(.5, -.5) * extent;
    int2 pixel = int2(clamp(input.position.xy * pc.depthScale + jitter, 0, extent - 1));
    if (input.gridZ > pc.cut + 1e-5 || sceneDepth.Load(int3(pixel, 0)) > input.position.z)
        discard;
    return float4(pc.color.rgb, pc.color.a * saturate(input.edge.y - abs(input.edge.x)));
}
