Texture2D<float> sceneDepth;

[shader("fragment")]
float fragMain(float4 position : SV_Position) : SV_Target
{
    uint w, h;
    sceneDepth.GetDimensions(w, h);
    int2 start = int2(position.xy) * 16;
    int2 end = min(start + 16, int2(w, h));
    float nearest = 0;
    for (int y = start.y; y < end.y; ++y)
        for (int x = start.x; x < end.x; ++x)
            nearest = max(nearest, sceneDepth[int2(x, y)]);
    return nearest;
}
