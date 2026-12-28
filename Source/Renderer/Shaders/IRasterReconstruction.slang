import ICommon;
import IMath;
import IGPUScene;
import IFlags;
import IScreenSpace;
import IRasterMaterial;
import IRasterScreenIndirect;

// All filtered data lives on the lighting grid until publication. A zero age
// denotes a hole. Zero radiance with a positive age is an actual observation.
[[vk::push_constant]] RasterDirectSettings settings;
uint2 GridSize() { return uint2(settings.width, settings.height); }

uint2 RenderSize() { return uint2(globalParams.fbWidth, globalParams.fbHeight); }
uint2 Receiver(uint2 tap) { return RasterSamplePixel(tap, RenderSize(), GridSize()); }
float Energy(float3 c) { return dot(c, float3(0.2126f, 0.7152f, 0.0722f)); }

// Store the root second moment so the whole FP16 radiance range survives.
float2 ObservedConfidence(float4 moments)
{
    float2 ratio = moments.xz / max(moments.yw, 1e-6f);
    return select(moments.yw <= 1e-6f, float2(1), saturate(ratio * ratio));
}
