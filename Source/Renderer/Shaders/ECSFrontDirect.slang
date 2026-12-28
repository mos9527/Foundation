import ICommon;
import IFlags;
import IMath;
import IGPUScene;
import IMaterialTexture;
import IRasterMaterial;
import IScreenSpace;
import IBindless;
import ITables;
import IBxDF;
import IBSDF;
import ILight;
import IAnalyticLight;
#if OIT_RT
import ISceneRay;
RaytracingAccelerationStructure scene;
#endif

uniform UBO globalParams;
ByteAddressBuffer instances, primitive, dynamicPrimitives, materials, lights;
SamplerState materialSampler;
import IGPUMotion;
#include "ILayerDirect.slang"

struct FrontParams { uint localLights, frame, history, stats, transmissionShadows; };
[[vk::push_constant]] FrontParams pc;
StructuredBuffer<uint> frontTiles;
ByteAddressBuffer previousPoses;
Texture2D<uint> frontInstance, frontPrimitive, prevInstance, prevPrimitive;
Texture2D<float> frontDepth, prevDepth;
Texture2D<float4> frontBase, frontNormal, prevNormal;
Texture2D<float2> frontInterface;
Texture2D<float4> prevDiffuse, prevSpecular;
RWTexture2D<float4> nextDiffuse, nextSpecular;

// Project this interface into the previous jittered camera. Opaque motion belongs to
// the surface behind it. Moving and deforming receivers start a fresh history.
bool HistoryPixel(uint2 size, float3 p, uint tag, uint triangle, GSInstance inst, float3 n,
                  float roughness, out uint2 tap)
{
    tap = 0;
    if (!pc.history || GSInstanceIsDynamic(inst)) return false;
    let pose = GSPreviousInstancePose(previousPoses, globalParams.previousPoses, tag - 1);
    if (pose.state == GSInstanceMotionState.Moving || pose.state == GSInstanceMotionState.NewInstance)
        return false;
    float4 clip = mul(globalParams.previousViewProj, float4(p, 1));
    if (clip.w <= 0 || clip.z <= 0 || clip.z > clip.w) return false;
    float2 uv = clip.xy / clip.w * float2(.5f, -.5f) + .5f;
    if (any(uv < 0) || any(uv >= 1) || !all(isfinite(uv))) return false;
    tap = min(uint2(uv * size), size - 1);
    if (prevInstance[tap] != tag || prevPrimitive[tap] != triangle) return false;
    float expected = clip.z / clip.w;
    float tolerance = globalParams.cameraProjection == uint(CameraProjection.Orthographic) ? .0001f : .02f * expected;
    if (abs(prevDepth[tap] - expected) > tolerance) return false;
    float4 old = prevNormal[tap];
    return dot(n, unpackUnitOctahedralSnorm(old.xy)) > lerp(.999f, .95f, roughness);
}

float4 Accumulate(float3 sample, float4 previous, float limit)
{
    float age = min(previous.a + 1, limit);
    return float4(lerp(previous.rgb, sample, rcp(age)), age);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID, uint2 tile : SV_GroupID)
{
    uint2 size = uint2(globalParams.fbWidth, globalParams.fbHeight);
    if (!frontTiles[tile.y * ((size.x + 7) / 8) + tile.x] || any(pixel >= size)) return;
    uint tag = frontInstance[pixel];
    // Empty pixels are never sampled. The previous ID target is cleared on every capture.
    if (!tag) return;
    GSInstance inst = GSLoad<GSInstance>(instances, globalParams.instances.offset + tag - 1);
    float3 p = ReconstructScreenPosition(pixel, frontDepth[pixel], size, globalParams.inverseViewProj);
    float4 base = frontBase[pixel], surface = frontNormal[pixel];
    float3 n = unpackUnitOctahedralSnorm(surface.xy);
    bool diffuseOnly = (globalParams.dbgMaterialFlags & uint(MaterialFlagsBits.DbgDiffuseOnly)) != 0;
    float3 d = 0, s = 0;
    uint queries = LayerDirect(pixel, pc.frame, inst.materialIndex, pc.localLights,
                               p, SurfaceToCamera(globalParams, p), n, base.rgb, float2(base.w, surface.z),
                               surface.w, diffuseOnly, frontInterface[pixel].x, d, s,
                               pc.transmissionShadows != 0 || inst.rasterQueue != RasterQueue::Transmission);
    if (pc.stats)
    {
        InterlockedAdd(frontStats[2], queries);
        InterlockedAdd(frontStats[5], 1u);
    }
    if (!all(isfinite(d)) || !all(isfinite(s)) || any(d > 65504) || any(s > 65504))
    {
        nextDiffuse[pixel] = 0;
        nextSpecular[pixel] = 0;
        return;
    }
    float4 hd = 0, hs = 0;
    uint2 tap;
    if (HistoryPixel(size, p, tag, frontPrimitive[pixel], inst, n, base.w, tap))
    {
        hd = prevDiffuse[tap];
        hs = prevSpecular[tap];
        if (pc.stats && hd.a > 0) InterlockedAdd(frontStats[4], 1u);
    }
    nextDiffuse[pixel] = Accumulate(d, hd, 8);
    nextSpecular[pixel] = Accumulate(s, hs, 1 + round(7 * base.w));
}
