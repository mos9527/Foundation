import ICommon;
import IFlags;

uniform UBO globalParams;
Texture2D<float4> sceneColor;
Texture2D<float> sceneDepth, tileDepth;

// Signed major-axis radius in pixels. Reverse-Z zero gives the sky its far-field radius.
float CircleOfConfusion(float depth, float scale)
{
    float invFocus = rcp(max(globalParams.focalDistance, 1e-5));
    float defocus;
    if (globalParams.cameraProjection == uint(CameraProjection::Orthographic))
    {
        float viewZ = (globalParams.proj[2][3] - depth) / globalParams.proj[2][2];
        defocus = viewZ * invFocus - 1.0;
    }
    else
        defocus = invFocus - depth / max(globalParams.zNear, 1e-5);
    // Limit the footprint to one tile in either direction.
    return clamp(scale * defocus, -16.0, 16.0);
}

[shader("fragment")]
float4 fragMain(float4 position : SV_Position) : SV_Target
{
    int2 p = int2(position.xy);
    int2 last = int2(globalParams.fbWidth, globalParams.fbHeight) - 1;
    float4 center = sceneColor[p];
    float squeeze = rcp(max(globalParams.apertureRatio, 0.01));
    float2 axes = float2(squeeze, 1) / max(squeeze, 1.0);
    float scale = globalParams.aperture * globalParams.fbHeight * max(squeeze, 1.0)
        / (2.0 * max(abs(globalParams.cameraTanHalfFov.y), 1e-5));
    float coc = CircleOfConfusion(sceneDepth[p], scale);
    int2 tile = p / 16;
    float nearest = 0;
    for (int y = max(tile.y - 1, 0); y <= min(tile.y + 1, last.y / 16); ++y)
        for (int x = max(tile.x - 1, 0); x <= min(tile.x + 1, last.x / 16); ++x)
            nearest = max(nearest, tileDepth[int2(x, y)]);
    float nearRadius = max(0.0, -CircleOfConfusion(nearest, scale));
    float radius = abs(coc);
    if (max(nearRadius, radius) < 0.5)
        return center;

    // Sample a stable spiral over the lens. The polygon boundary and anamorphic stretch
    // follow the camera axes. Near and far points project the aperture in opposite directions.
    float blades = float(globalParams.apertureBlades);
    float halfSector = 3.14159265 / max(blades, 3.0);
    float3 backColor = 0, frontColor = 0;
    float backWeight = 0, frontWeight = 0;
    int taps = int(clamp(ceil(max(nearRadius, radius) * 3.0), 8.0, 48.0));
    for (int i = 0; i < taps; ++i)
    {
        float r = sqrt((float(i) + 0.5) / float(taps));
        float angle = float(i) * 2.39996323;
        float2 lens = float2(cos(angle), -sin(angle)) * axes * r;
        if (blades >= 3.0)
        {
            float sector = frac((angle - globalParams.apertureRotation) / (2.0 * halfSector) + 0.5) - 0.5;
            lens *= cos(halfSector) / cos(sector * 2.0 * halfSector);
        }
        if (radius >= 0.5)
        {
            int2 q = clamp(p - int2(round(lens * radius)), 0, last);
            float other = CircleOfConfusion(sceneDepth[q], scale);
            // Gather the far layer, including the surface revealed behind a blurred foreground edge.
            float weight = coc < 0 ? float(other > coc + 0.5) : saturate(other - r * radius + 0.5);
            backColor += weight * sceneColor[q].rgb;
            backWeight += weight;
        }
        if (nearRadius >= 0.5)
        {
            int2 q = clamp(p + int2(round(lens * nearRadius)), 0, last);
            float other = -CircleOfConfusion(sceneDepth[q], scale);
            float coverage = saturate(other - r * nearRadius + 0.5);
            float weight = other >= 0.5 ? coverage * nearRadius * nearRadius / max(other * other, 0.25) : 0.0;
            frontColor += weight * sceneColor[q].rgb;
            frontWeight += weight;
        }
    }
    float3 back = backWeight > 0 ? backColor / backWeight : center.rgb;
    float3 front = frontColor / max(frontWeight, 1e-5);
    return float4(lerp(back, front, saturate(frontWeight / float(taps))), center.a);
}
