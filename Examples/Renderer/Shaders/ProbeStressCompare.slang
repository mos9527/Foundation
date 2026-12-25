Texture2D<float4> octants;
Texture2D<float4> exactRT;
RWTexture2D<float4> panels;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 p : SV_DispatchThreadID)
{
    uint w, h;
    octants.GetDimensions(w, h);
    if (p.x >= w || p.y >= h) return;

    float3 a = octants[p].rgb;
    float3 b = exactRT[p].rgb;
    // Only the exterior emits red. Blue comes from the room side.
    float leak = max(a.r - b.r, 0);
    float loss = max(b.b - a.b, 0);
    float3 delta = leak * float3(2, .16, .01) + loss * float3(0, 1, 2);
    panels[p] = float4(a, 1);
    panels[p + uint2(w, 0)] = float4(b, 1);
    panels[p + uint2(2 * w, 0)] = float4(delta + .05 * b.b, 1);
}
