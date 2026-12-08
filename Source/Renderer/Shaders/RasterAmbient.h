// In a probe pass, covered pixels store local diffuse RGB and negative specular sky
// occlusion in A. Uncovered pixels store zero RGB and positive diffuse sky weight.
// The two uses of alpha are mutually exclusive. Reads must be point samples.
float3 RasterAmbientDiffuse(float4 ambient, float3 sky, bool hasProbes)
{
    return hasProbes ? ambient.rgb + max(ambient.a, 0) * sky : ambient.r * sky;
}

float RasterSkyVisibility(float4 ambient)
{
    return 1 + min(ambient.a, 0);
}
