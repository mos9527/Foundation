#include "IRasterReconstruction.slang"
import IGPUMotion;

Texture2DArray<float4> observedDiffuse, observedSpecular;
Texture2DArray<float4> prevDiffuse, prevSpecular, prevMoments;
Texture2DArray<uint> prevSurface;
Texture2D<float2> motion;
ByteAddressBuffer instances, previousPoses;

RWTexture2DArray<float4> nextDiffuse, nextSpecular, nextMoments;
RWTexture2DArray<uint> nextSurface;
[[vk::image_format("rgba8")]] RWTexture2DArray<float4> confidenceOut;

float3 ToYCoCg(float3 c)
{
    return float3(dot(c, float3(.25f, .5f, .25f)), (c.r - c.b) * .5f, (2*c.g - c.r - c.b) * .25f);
}
float3 ToRGB(float3 c) { return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }

struct History
{
    float4 d, s, moments;
};

// The high four bits of the receiver record carry the furthest geometry test
// reached by any tap. The two lighting streams share this geometry decision.
History Reproject(uint3 at, uint2 pixel, uint id, float3 normal, float roughness, float z, out uint reason)
{
    History h = {};
    reason = 1; // Reset or disabled.
    if (!settings.history || globalParams.frameNumber == 0) return h;
    float2 size = RenderSize();
    float3 world = ReconstructScreenPosition(pixel, z, size, globalParams.inverseViewProj);
    reason = 2; // New or invalid pose.
    let pose = GSPreviousInstancePose(previousPoses, globalParams.previousPoses, id);
    if (pose.state == GSInstanceMotionState.NewInstance) return h;
    if (pose.state == GSInstanceMotionState.Moving)
    {
        let inst = GSLoad<GSInstance>(instances, globalParams.instances.offset + id);
        if (any(abs(inst.scale) <= 1e-8f)) return h;
        float3 local = inst.rotation.conjugate().rotate(world - inst.transform) / inst.scale;
        world = GSTransformPreviousPoint(pose, local);
    }
    reason = 3; // Outside the previous view.
    float4 clip = mul(globalParams.previousViewProj, float4(world, 1));
    if (clip.w <= 0 || clip.z <= 0 || clip.z > clip.w) return h;
    // Geometry motion cancels projection jitter. Restore the history grid's exact offset once.
    float2 jitter = (globalParams.previousRasterJitterNDC - globalParams.rasterJitterNDC) * float2(.5f, -.5f);
    float2 uv = (pixel + .5f) / size + motion[pixel] + jitter;
    if (any(uv < 0) || any(uv >= 1) || !all(isfinite(uv))) return h;
    reason = 2;
    if (pose.state == GSInstanceMotionState.Untracked &&
        any(abs(uv - (clip.xy / clip.w * float2(.5f, -.5f) + .5f)) * size > .75f)) return h;

    float2 center = uv * size - .5f;
    uint2 lo, hi, p0, p1;
    float2 f;
    RasterFilterFootprint(uint2(max(center, 0)), RenderSize(), GridSize(), lo, hi, p0, p1, f);
    f = saturate((center - float2(p0)) / max(float2(p1 - p0), 1));
    float expected = clip.z / clip.w;
    reason = 4; // Receiver ID.
    float total = 0;
    [unroll] for (uint i = 0; i < 4; ++i)
    {
        uint2 tap = uint2(i & 1 ? hi.x : lo.x, i & 2 ? hi.y : lo.y);
        float w = (i & 1 ? f.x : 1-f.x) * (i & 2 ? f.y : 1-f.y);
        if (w <= 0 || prevSurface[uint3(tap, 0)] != id) continue;
        reason = max(reason, 5u);
        float prevZ = asfloat(prevSurface[uint3(tap, 1)]);
        float tolerance = globalParams.cameraProjection == uint(CameraProjection.Orthographic)
            ? 0.0001f : .025f * expected;
        if (abs(prevZ - expected) > tolerance) continue;
        uint packed = prevSurface[uint3(tap, 2)];
        float3 prevNormal = unpackUnitOctahedralSnorm(float2(packed & 1023, (packed >> 10) & 1023) / 511.5f - 1);
        reason = max(reason, 6u);
        if (dot(normal, prevNormal) < .92f) continue;
        reason = max(reason, 7u);
        if (abs(roughness - float((packed >> 20) & 255) / 255) > .1f) continue;
        reason = 8; // Geometry accepted. A particular stream may still lack samples.
        uint3 t = uint3(tap, at.z);
        float4 d = prevDiffuse[t];
        if (d.a <= 0) continue;
        h.d += w * d;
        h.s += w * prevSpecular[t];
        float4 m = prevMoments[t];
        m.yw *= m.yw;
        h.moments += w * m;
        total += w;
    }
    if (total > 1e-4f)
    {
        h.d /= total;
        h.s /= total;
        h.moments /= total;
        h.moments.yw = sqrt(h.moments.yw);
    }
    else h = {};
    return h;
}

struct Bounds
{
    float3 sum, squares, peak;
    [mutating] void Add(float3 rgb)
    {
        peak = max(peak, rgb);
        float3 c = ToYCoCg(rgb);
        sum += c;
        squares += c * c;
    }

    float Clip(float n, float3 current, inout float3 history, float trust)
    {
        float3 mean = sum / n;
        float3 sigma = sqrt(max(squares / n - mean * mean, 0));
        float3 range = sigma * (1.5f + trust) + .001f;
        float3 c = ToYCoCg(current);
        float3 old = ToYCoCg(history);
        float3 bounded = clamp(old, min(c, mean - range), max(c, mean + range));
        float confidence = saturate(1 - length((old - bounded) / max(range, .02f)));
        // Independent YCoCg bounds can reconstruct a color absent from every
        // current sample. Limit the clipped endpoint before restoring trusted history.
        float3 clipped = clamp(ToRGB(bounded), 0, peak);
        history = lerp(clipped, history, confidence);
        return confidence;
    }
};

// A workgroup shares the 5x5 neighborhoods, including a two-texel border.
groupshared float4 tileD[144], tileS[144];
groupshared uint tileID[144];

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 at : SV_DispatchThreadID, uint3 lane : SV_GroupThreadID, uint index : SV_GroupIndex)
{
    for (uint i = index; i < 144; i += 64)
    {
        int2 pos = int2(at.xy - lane.xy) + int2(i % 12, i / 12) - 2;
        uint3 t = uint3(clamp(pos, 0, int2(GridSize()) - 1), at.z);
        tileD[i] = observedDiffuse[t];
        tileS[i] = observedSpecular[t];
        tileID[i] = instanceID[Receiver(t.xy)];
    }
    GroupMemoryBarrierWithGroupSync();
    if (any(at.xy >= GridSize())) return;
    uint2 pixel = Receiver(at.xy);
    uint center = (lane.y + 2) * 12 + lane.x + 2;
    float4 d = tileD[center], s = tileS[center];
    float z = depth[pixel];
    float4 packed = RT1[pixel];
    float roughness = RT0[pixel].a;
    bool surface = z > EPS && !RasterUnlit(packed);
    uint id = surface ? tileID[center] : ~0u;
    uint reason = 0;
    History h = {};
    float2 shading = 0, agreement = 0;
    if (surface)
    {
        h = Reproject(at, pixel, id, unpackUnitOctahedralSnorm(packed.xy * 2 - 1), roughness, z, reason);
        bool valid = h.d.a > 0;
        float2 oldAge = float2(h.d.a, h.s.a);
        float2 observed = ObservedConfidence(h.moments);
        // The prior is a heuristic. Estimate variance from earlier, unfiltered observations.
        float2 reliability = saturate((oldAge - 1) / 7);
        float2 prior = max(d.a, 0);
        shading = settings.confidence == 1 ? prior :
                  settings.confidence == 2 ? (valid ? observed : 0) : lerp(prior, observed, reliability);
        if (d.a >= 0)
        {
            if (valid)
            {
                Bounds db = {}, sb = {};
                float count = 0;
                [unroll] for (int y = -2; y <= 2; ++y)
                [unroll] for (int x = -2; x <= 2; ++x)
                {
                    int j = int(center) + y * 12 + x;
                    if (tileD[j].a < 0 || tileID[j] != id) continue;
                    db.Add(tileD[j].rgb);
                    sb.Add(tileS[j].rgb);
                    ++count;
                }
                agreement.x = db.Clip(count, d.rgb, h.d.rgb, shading.x);
                agreement.y = sb.Clip(count, s.rgb, h.s.rgb, shading.y);
            }
            // Count actual observations independently of the EMA time constant. Even a
            // dominant proposal must eventually yield to observed area-light variance.
            float2 age = min(oldAge + 1, 32);
            float2 horizon = lerp(4.f, 12.f, agreement) * (1 - .8f * shading);
            float2 blend = 1 / min(age, max(horizon, 2));
            h.d = float4(lerp(h.d.rgb, d.rgb, blend.x), age.x);
            h.s = float4(lerp(h.s.rgb, s.rgb, blend.y), age.y);
            float2 energy = float2(Energy(d.rgb), Energy(s.rgb));
            float2 t = 1 / min(age, 12);
            h.moments.xz = lerp(h.moments.xz, energy, t);
            h.moments.yw = sqrt(lerp(h.moments.yw * h.moments.yw, energy * energy, t));
        }
        // A skipped phase retains the reprojected signal, age and moments verbatim.
        else if (valid)
        {
            // The sampling-only prior remains zero on a skip. The observed-only
            // mode can still use the reprojected moments without a new sample.
            agreement = 1;
        }
    }
    if (at.z == 0)
    {
        uint2 oct = uint2(round(packed.xy * 1023));
        nextSurface[uint3(at.xy, 0)] = id;
        nextSurface[uint3(at.xy, 1)] = asuint(z);
        nextSurface[uint3(at.xy, 2)] = oct.x | (oct.y << 10) | (uint(round(roughness * 255)) << 20) | (reason << 28);
    }
    nextDiffuse[at] = clamp(h.d, 0, 65504);
    nextSpecular[at] = clamp(h.s, 0, 65504);
    nextMoments[at] = min(h.moments, 65504);
    confidenceOut[at] = float4(shading, agreement);
}
