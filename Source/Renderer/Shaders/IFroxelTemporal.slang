[[vk::push_constant]] FroxelLightingPush pc;
Texture2D<float> visibleSlices, previousVisibleSlices;
Texture3D<float4> previousLighting;
RWTexture3D<float4> fogCells;

bool FroxelOccluded(uint3 id)
{
    if (!pc.field.depthCull) return false;
    return id.z >= visibleSlices[id.xy];
}

bool ReprojectFroxel(FroxelRay center, uint slice, float sigma, out float3 uvw, out float4 history)
{
    history = 0;
    uvw = 0;
    if (pc.historyWeight <= 0 || sigma <= 0) return false;

    // Reproject the grid-space center, not the jittered sample or the arithmetic midpoint of log edges.
    FroxelGrid grid = pc.field.grid;
    float3 p = center.origin + center.axis * FroxelEdge(grid, slice + .5f);
    float4 clip = mul(globalParams.previousViewProj, float4(p, 1));
    if (clip.w <= 0) return false;
    if (!FroxelOrtho() && dot(normalize(center.axis), normalize(p - globalParams.sharcPreviousCameraPosition.xyz)) < .97f)
        return false;
    float2 uv = (clip.xy / clip.w - globalParams.previousRasterJitterNDC) * float2(.5f,-.5f) + .5f;
    float z = FroxelOrtho() ? FroxelViewDepth(clip.z) : clip.w;
    if (any(uv < 0) || any(uv >= 1) || z < FroxelEdge(grid, 0) || z >= FroxelEdge(grid, grid.slices)) return false;

    float layer = FroxelLayer(grid, z);
    if (pc.field.depthCull)
    {
        float2 p = uv * float2(grid.width, grid.height) - .5f;
        float limit;
        if (all(abs(p - round(p)) < .001f))
            limit = previousVisibleSlices[uint2(round(p))];
        else
        {
            float4 limits = previousVisibleSlices.GatherRed(fogSampler, uv);
            limit = min(min(limits.x, limits.y), min(limits.z, limits.w));
        }
        if (limit < grid.slices && layer > limit - .5f + .001f) return false;
    }
    uvw = float3(uv, layer / grid.slices);
    float4 prior = previousLighting.SampleLevel(fogSampler, uvw, 0);
    if (!all(isfinite(prior)) || abs(prior.a - sigma) >= .25f * sigma) return false;
    history = prior;
    return true;
}

// The history texture is RGBA16F. Use the same representable extinction for
// rescaling and storing history. For thin media, FP32 sigma / FP16 sigma can
// exceed 1 / historyWeight even at a stationary sample.
float StoredFroxelExtinction(float sigma)
{
    return f16tof32(f32tof16(min(sigma, 65504.f)));
}

float4 ResolveFroxelSource(float4 cell, bool valid, float4 prior)
{
    if (cell.a <= 0) return 0;
    bool diagnostic = pc.field.display == 10 || pc.field.display == 11;
    if (diagnostic) cell.rgb /= cell.a;
    cell.a = StoredFroxelExtinction(cell.a);
    if (valid)
        cell.rgb = lerp(cell.rgb, prior.rgb * (diagnostic ? 1.f : cell.a / prior.a), pc.historyWeight);
    if (pc.field.display == 13)
        cell.rgb = valid ? float3(0, pc.historyWeight, 0) : float3(1, 0, 0);
    return min(cell, 65504.f);
}

struct FroxelLightSample
{
    FroxelRay ray;
    float3 direction;
    uint2 pixel;
    float fraction;

    // Keep extinction and emission live at the stable center. Jitter lighting inside the clipped medium.
    float3 Position(GSFogVolume medium, float a, float b, float3 fallback)
    {
        float begin = a, end = b;
        if (pc.missSamples == 0 || !FogInterval(medium, ray.origin, ray.axis, begin, end)) return fallback;
        return ray.origin + ray.axis * lerp(begin, end, fraction);
    }
};

FroxelLightSample LightSampleInFroxel(uint2 xy, uint index)
{
    float3 offset = pc.jitter[index];
    float2 uv = (xy + offset.xy) / float2(pc.field.grid.width, pc.field.grid.height);
    FroxelLightSample sample;
    sample.ray = GridRay(uv);
    sample.direction = normalize(sample.ray.axis);
    sample.pixel = uint2(uv * float2(globalParams.fbWidth, globalParams.fbHeight));
    sample.fraction = offset.z;
    return sample;
}
