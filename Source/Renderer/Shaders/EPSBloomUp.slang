Texture2D<float4> baseColor, glow;
SamplerState linearClamp;

[shader("fragment")]
float4 fragMain(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    uint w, h;
    glow.GetDimensions(w, h);
    float2 d = .5 / float2(w, h);
    float3 blurred = glow.SampleLevel(linearClamp, uv - d, 0).rgb
                   + glow.SampleLevel(linearClamp, uv + d, 0).rgb
                   + glow.SampleLevel(linearClamp, uv + float2(-d.x, d.y), 0).rgb
                   + glow.SampleLevel(linearClamp, uv + float2(d.x, -d.y), 0).rgb;
    return float4(lerp(baseColor[int2(position.xy)].rgb, .25 * blurred, .65), 1);
}
