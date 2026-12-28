import IGPUMotion;

Texture2D<float2> motion;
ByteAddressBuffer instances, previousPoses;

// Reproject a raster receiver into full-resolution pixel coordinates. Each caller maps
// this point to its own history grid. Reasons 2 and 3 also drive the direct debug view.
bool PreviousRasterReceiver(uint2 pixel, uint id, float z, out float2 center, out float expected, out uint reason)
{
    center = 0;
    expected = 0;
    float2 size = float2(globalParams.fbWidth, globalParams.fbHeight);
    float3 world = ReconstructScreenPosition(pixel, z, size, globalParams.inverseViewProj);
    reason = 2; // New or invalid pose.
    let pose = GSPreviousInstancePose(previousPoses, globalParams.previousPoses, id);
    if (pose.state == GSInstanceMotionState.NewInstance) return false;
    if (pose.state == GSInstanceMotionState.Moving)
    {
        let inst = GSLoad<GSInstance>(instances, globalParams.instances.offset + id);
        if (any(abs(inst.scale) <= 1e-8f)) return false;
        float3 local = inst.rotation.conjugate().rotate(world - inst.transform) / inst.scale;
        world = GSTransformPreviousPoint(pose, local);
    }
    reason = 3; // Outside the previous view.
    float4 clip = mul(globalParams.previousViewProj, float4(world, 1));
    if (clip.w <= 0 || clip.z <= 0 || clip.z > clip.w) return false;
    // Geometry motion cancels projection jitter. Restore the history grid's exact offset once.
    float2 jitter = (globalParams.previousRasterJitterNDC - globalParams.rasterJitterNDC) * float2(.5f, -.5f);
    float2 uv = (pixel + .5f) / size + motion[pixel] + jitter;
    if (any(uv < 0) || any(uv >= 1) || !all(isfinite(uv))) return false;
    reason = 2;
    if (pose.state == GSInstanceMotionState.Untracked &&
        any(abs(uv - (clip.xy / clip.w * float2(.5f, -.5f) + .5f)) * size > .75f)) return false;

    center = uv * size - .5f;
    expected = clip.z / clip.w;
    return true;
}
