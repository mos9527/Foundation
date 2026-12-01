#pragma once

#include "GPUScene.hpp"
#include "Renderer.hpp"
#include "RenderFeature.hpp"
#include "Shaders/PostprocessSettings.h"

namespace Postprocess
{
enum class InjectionPoint
{
    AfterRenderer,     // May replace diffuse/specular before composition.
    BeforeTonemapping, // May replace scene-linear color for subsequent features.
    PrepareDisplay,    // Builds auxiliary textures consumed by the final display shader.
};

struct FeatureContext
{
    Renderer* renderer;
    RendererResources const& resources;
    RendererOutputs& outputs;
    ResourceHandle color{kInvalidHandle}; // Full-res replacement for diffuse + specular, in aovFormat.
    ResourceHandle bloom{kInvalidHandle}; // Filtered glow, added in the display shader.
    ResourceHandle cameraMeter{kInvalidHandle}; // CameraMeterReading, available after the frame fence.
    // Materialize diffuse + specular only when a feature needs one linear HDR texture.
    [[nodiscard]] ResourceHandle SceneColor();
    // Reuse the denoiser's previous-minus-current UVs or publish them on first request.
    [[nodiscard]] ResourceHandle MotionVectors() const;
};

using Feature = RenderFeature<FeatureContext, InjectionPoint::BeforeTonemapping>;

// Call after building any renderer. AfterRenderer features may replace the supplied AOV
// handles. Pass a copy to keep the originals for diagnostics or a before/after comparison.
// The display pass consumes color (or the AOV sum) and optional bloom.
void BuildStack(FeatureContext& ctx, Span<const Feature> features);

struct MotionBlurConfig
{
    float shutterMs{40.f};
    float frameSeconds{1.f / 60.f}; // Interval between the two poses, retained while animation is paused.
    uint32_t maxSamples{16};
};

struct BloomConfig
{
    float threshold{1.f}; // Scene-linear luminance
    float intensity{.15f};
};

struct CameraMeterConfig
{
    bool autoExposure{}, autoFocus{}, histogram{};
    float2 focusPoint{.5f, .5f}; // Normalized viewport coordinates, origin at top left.
    bool Enabled() const { return autoExposure || autoFocus || histogram; }
};

[[nodiscard]] Feature CameraMeterFeature(CameraMeterConfig const* config);
[[nodiscard]] Feature MotionBlurFeature(MotionBlurConfig const* config);
[[nodiscard]] Feature DepthOfFieldFeature();
[[nodiscard]] Feature BloomFeature(BloomConfig const* config);

inline constexpr float kMinTemperature = 2500.f, kMaxTemperature = 15000.f;
// Correct the estimated illuminant to D65 in linear BT.709. Tint ranges from -100 (green) to +100 (magenta).
[[nodiscard]] mat3 WhiteBalanceMatrix(float kelvin, float tint);

enum class ViewLUTDomain
{
    SDR,
    HDR,
};

struct ViewLUTEntry
{
    const char* label;
    const char* path;
};

[[nodiscard]] Span<ViewLUTEntry const> EnumerateViewLUTEntries(ViewLUTDomain domain);
[[nodiscard]] int GetDefaultViewLUTIndex(ViewLUTDomain domain);
[[nodiscard]] int GetExternalViewLUTIndex(ViewLUTDomain domain);
[[nodiscard]] uint32_t MatchViewLUTIndex(ViewLUTDomain domain, StringView view, StringView look, uint32_t defaultIndex);
[[nodiscard]] String ResolveSelectedViewLUTPath(ViewLUTDomain domain, int& index, String const& externalPath);

[[nodiscard]] RHIResourceFormat GetPostprocessOutputFormat(bool hdr);
[[nodiscard]] uint32_t ResolvePostprocessViewLutIndex(TextureHandle sdrViewLut, TextureHandle hdrViewLut,
                                                      bool useHdrViewLut);
} // namespace Postprocess
