import ICommon;
import IMath;
import IFlags;
import IGPUScene;

public GSInstancePose GSPreviousInstancePose(ByteAddressBuffer poses, GSOffsetCount range, uint index)
{
    if (index < range.count)
        return GSLoad<GSInstancePose>(poses, range.offset + index);
    GSInstancePose pose;
    pose.transform = 0.0;
    pose.rotation = quat(float4(0, 0, 0, 1));
    pose.scale = 1.0;
    pose.state = uint(GSInstanceMotionState.Untracked);
    return pose;
}

public float3 GSTransformPreviousPoint(GSInstancePose pose, float3 local)
{
    return pose.rotation.rotate(local * pose.scale) + pose.transform;
}

// Project both poses with the current raster jitter so it cancels in their screen displacement.
public float4 GSPreviousClipAtCurrentJitter(UBO view, float4 world)
{
    if (view.motionHistoryHeld != 0u)
        return mul(view.proj, mul(view.view, world));
    float4 clip = mul(view.previousViewProj, world);
    clip.xy += (view.rasterJitterNDC - view.previousRasterJitterNDC) * clip.w;
    return clip;
}
