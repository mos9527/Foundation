import IGPUScene;
import IGPUMesh;
import ICommon;
import IGPUMotion;
import IFlags;

uniform UBO globalParams;
Texture2D<uint> sceneID;
Texture2D<float> sceneDepth;
ByteAddressBuffer instances, previousPoses;
ByteAddressBuffer dynamicPrimitives;

struct Draw { uint instanceIndex; };
[[vk::push_constant]] Draw pc;

struct Varying
{
    float4 pos : SV_Position;
    float4 current : TEXCOORD0;
    float4 previous : TEXCOORD1;
    nointerpolation uint instanceIndex : TEXCOORD2;
};

[shader("vertex")]
Varying vertMain(uint vertexID : SV_VertexID)
{
    GSInstance inst = GSLoad<GSInstance>(instances, globalParams.instances.offset + pc.instanceIndex);
    float3 current, previous;
    uint historyOffset, index;
    bool isCurve = GSInstanceType(inst) == kGSInstanceTypeCurve;
    if (isCurve)
    {
        let curve = GSGPUCurveOpen(dynamicPrimitives, inst.resourceOffset);
        index = GSGPUMeshRead(curve.indices, vertexID);
        current = float3(GSGPUMeshRead(curve.vertices, index).position);
        historyOffset = curve.historyOffset;
    }
    else
    {
        let mesh = GSGPUMeshOpen(dynamicPrimitives, inst.resourceOffset);
        index = GSGPUMeshRead(mesh.indices, vertexID);
        current = GSGPUMeshRead(mesh.vertices, index).position;
        historyOffset = mesh.historyOffset;
    }
    bool valid = GSPreviousPosition(dynamicPrimitives, historyOffset, index, isCurve, current, previous);
    current = inst.rotation.rotate(current * inst.scale) + inst.transform;
    let pose = GSPreviousInstancePose(previousPoses, globalParams.previousPoses, pc.instanceIndex);
    valid = valid && pose.state != GSInstanceMotionState.NewInstance;
    previous = pose.state == GSInstanceMotionState.Moving ? GSTransformPreviousPoint(pose, previous)
        : inst.rotation.rotate(previous * inst.scale) + inst.transform;
    Varying output;
    output.current = mul(globalParams.proj, mul(globalParams.view, float4(current, 1)));
    output.previous = valid ? GSPreviousClipAtCurrentJitter(globalParams, float4(previous, 1)) : output.current;
    output.pos = output.current;
    output.instanceIndex = pc.instanceIndex;
    return output;
}

[shader("fragment")]
float2 fragMain(Varying input) : SV_Target0
{
    int3 pixel = int3(int2(input.pos.xy), 0);
    // Multiple layers of the same cutout mesh share an instance ID. Match visible depth
    // as well, allowing the subpixel offset between raster coverage and a PT primary ray.
    float tolerance = max(1e-6, abs(ddx(input.pos.z)) + abs(ddy(input.pos.z)));
    if (sceneID.Load(pixel) != input.instanceIndex || abs(sceneDepth.Load(pixel) - input.pos.z) > tolerance)
        discard;
    if (input.previous.w <= 0.0 || globalParams.frameNumber == 0u)
        return 0.0;
    return (input.previous.xy / input.previous.w - input.current.xy / input.current.w) * float2(0.5, -0.5);
}
