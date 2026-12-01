import ICommon;
import IGPUScene;
import IGPUMotion;
import IFlags;

uniform UBO globalParams;
Texture2D<float> sceneDepth;
Texture2D<uint> sceneID;
ByteAddressBuffer instances, previousPoses;

[shader("fragment")]
float2 main(float4 position : SV_Position) : SV_Target0
{
    float2 uv = position.xy / float2(globalParams.fbWidth, globalParams.fbHeight);
    float z = sceneDepth.Load(int3(int2(position.xy), 0));
    // Homogeneous coordinates also reproject the sky at infinity for reverse Z = 0.
    float4 world = mul(globalParams.inverseViewProj, float4(uv * float2(2,-2) + float2(-1,1), z, 1));
    uint id = z > 0.0 ? sceneID.Load(int3(int2(position.xy), 0)) : ~0u;
    let pose = GSPreviousInstancePose(previousPoses, globalParams.previousPoses, id);
    if (pose.state == uint(GSInstanceMotionState.NewInstance))
        return 0.0;
    if (pose.state == uint(GSInstanceMotionState.Moving) && abs(world.w) > 1e-10)
    {
        let inst = GSLoad<GSInstance>(instances, globalParams.instances.offset + id);
        if (all(abs(inst.scale) > 1e-8))
        {
            float3 local = inst.rotation.conjugate().rotate(world.xyz / world.w - inst.transform) / inst.scale;
            world = float4(GSTransformPreviousPoint(pose, local), 1);
        }
    }
    else if (globalParams.motionHistoryHeld != 0u)
        return 0.0;
    float4 prev = GSPreviousClipAtCurrentJitter(globalParams, world);
    if (globalParams.frameNumber == 0u || prev.w <= 0.0)
        return 0.0;
    return prev.xy / prev.w * float2(0.5,-0.5) + 0.5 - uv;
}
