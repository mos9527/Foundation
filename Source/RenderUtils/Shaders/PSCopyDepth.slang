Texture2D<float> srcDepth;

[shader("fragment")]
float fragMain(float2 uv : TEXCOORD0) : SV_Depth
{
    uint w, h;
    srcDepth.GetDimensions(w, h);
    return srcDepth.Load(int3(min(uint2(uv * float2(w, h)), uint2(w, h) - 1), 0));
}
