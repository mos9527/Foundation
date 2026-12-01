Texture2D<float4> diffuse, specular;

[shader("fragment")]
float4 fragMain(float4 position : SV_Position) : SV_Target
{
    int2 p = int2(position.xy);
    return float4(diffuse[p].rgb + specular[p].rgb, 1);
}
