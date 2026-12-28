#include "IRasterReconstruction.slang"
import IBxDF;
import ITables;
#include "IRasterDirectFactor.slang"

Texture2DArray<float4> temporalD, temporalS, moments, confidence, observedDiffuse;
Texture2DArray<uint> receiver;
Texture2D<float4> radianceD, radianceS, rawD, rawS;
RWTexture2D<float4> diagnostic;

float3 HistoryStatus(uint reason, bool valid)
{
    switch (reason)
    {
        case 1: return .35f;
        case 2: return float3(.6f, .15f, 1);
        case 3: return float3(.15f, .35f, 1);
        case 4: return float3(1, 0, 1);
        case 5: return float3(1, .1f, .05f);
        case 6: return float3(1, .5f, 0);
        case 7: return float3(1, 1, 0);
        default: return valid ? float3(.1f, .8f, .3f) : 0;
    }
}

// Red shows diffuse, cyan shows specular. Equal values appear neutral.
float3 Pair(float2 v) { return v.xyy; }

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    if (any(pixel >= RenderSize())) return;
    float4 packed = RT1[pixel];
    float4 result = 0;
    if (depth[pixel] > EPS && !RasterUnlit(packed))
    {
        uint2 tap = ((pixel * 2 + 1) * GridSize()) / (2 * RenderSize());
        uint stream = min(settings.channel >> 8, settings.streams - 1);
        uint mode = settings.channel & 255;
        uint3 at = uint3(tap, stream);
        float4 d = radianceD[pixel], s = radianceS[pixel];
        bool match = instanceID[Receiver(tap)] == instanceID[pixel];
        if (mode == 0) result = float4(d.rgb + s.rgb, 1);
        else if (mode == 1) result = float4(d.rgb, 1);
        else if (mode == 2) result = float4(s.rgb, 1);
        else if (mode == 3 && match)
        {
            uint2 source = Receiver(tap);
            result = float4(rawD[tap].rgb * ScreenDiffuseAlbedo(RT0[source], RT1[source]) + rawS[tap].rgb, 1);
        }
        else if (mode == 4 && match)
        {
            float4 material = RT0[pixel];
            float3 p = ReconstructScreenPosition(pixel, depth[pixel], float2(RenderSize()), globalParams.inverseViewProj);
            float3 n = unpackUnitOctahedralSnorm(packed.xy * 2 - 1);
            float3 F0 = lerp(float3(F0FromIor(1.5f)), material.rgb, packed.z);
            float3 factor = SpecularMaterialFactor(n, SurfaceToCamera(globalParams, p), F0, material.a);
            result = float4(temporalD[at].rgb * ScreenDiffuseAlbedo(material, packed) + temporalS[at].rgb * factor, 1);
        }
        else if (mode >= 5)
        {
            float prior = observedDiffuse[at].a;
            float4 c = confidence[at];
            float age = temporalD[at].a;
            float4 m = moments[at];
            if (mode == 5)
                result.rgb = !match ? float3(1, 0, 1) : prior >= 0 ? float3(.1f, 1, .25f) :
                             age > 0 ? float3(.05f, .35f, 1) : float3(1, .1f, 0);
            else if (mode == 6) result.rgb = !match ? 1 : 1 - Pair(float2(d.a, s.a));
            else if (mode == 13)
                result.rgb = HistoryStatus(match ? receiver[uint3(tap, 2)] >> 28 : 4u, age > (prior < 0 ? 0 : 1));
            else if (match && age > 0)
            {
                if (mode == 7) result.rgb = max(prior, 0);
                if (mode == 8) result.rgb = Pair(ObservedConfidence(m));
                if (mode == 9) result.rgb = Pair(c.xy);
                if (mode == 10) result.rgb = Pair(c.zw);
                if (mode == 11) result.rgb = age / 32;
                if (mode == 14) result.rgb = Pair(saturate(log2(1 + max(m.yw*m.yw - m.xz*m.xz, 0)) / 8));
                if (mode == 12) result.rgb = Pair(saturate(sqrt(max(m.yw*m.yw - m.xz*m.xz, 0)) / max(m.xz, .01f)));
            }
        }
    }
    diagnostic[pixel] = min(result, 65504);
}
