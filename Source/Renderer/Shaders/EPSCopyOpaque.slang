Texture2D<float4> opaqueDiffuse, opaqueSpecular;
Texture2D<float> opaqueDepth;
Texture2D<uint> opaqueID;

struct Output
{
    float4 diffuse : SV_Target0;
    float4 specular : SV_Target1;
    uint instance : SV_Target2;
    float depth : SV_Depth;
};

[shader("fragment")]
Output main(float4 position : SV_Position)
{
    int2 p = int2(position.xy);
    return {opaqueDiffuse[p], opaqueSpecular[p], opaqueID[p], opaqueDepth[p]};
}
