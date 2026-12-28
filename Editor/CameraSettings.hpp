#pragma once
#include <Renderer/Postprocess.hpp>
#include <Renderer/Rasterizer/GTAO.hpp>
#include <Renderer/Rasterizer/TAA.hpp>
#include "Tables/Matcaps.hpp"
#include "ViewLUTs.hpp"
#include "Scene.hpp"

namespace Editor
{
    using Pipeline = RendererKind;
    enum class Display
    {
        Rendered,
        Normals,
        BaseColor,
        Position,
        TextureLOD,
        Diffuse,
        Specular,
        NEEATCoverage,
        NEEATLight,
        NEEATShare,
        Meshlet,
        Overdraw,
        LightTiles,
        Matcap,
        SHARCGrid,
        SHARCOccupancy,
        SHARCRadiance,
        RTDirect,
        RTVisibility,
        MotionVectors,
        VisibilityBuffer,
        DirectDenoiser,
        Count
    };
    inline bool IsNEEATDisplay(Display mode)
    {
        return mode == Display::NEEATCoverage || mode == Display::NEEATLight || mode == Display::NEEATShare;
    }
    struct ViewportResolution
    {
        const char* label;
        RHIExtent2D extent;
    };
    inline constexpr ViewportResolution viewportResolutions[] = {
        {"Preview", {}}, {"HD (1280 x 720)", {1280, 720}}, {"FHD (1920 x 1080)", {1920, 1080}},
        {"QHD (2560 x 1440)", {2560, 1440}}, {"UHD (3840 x 2160)", {3840, 2160}}};
    struct CameraFraming
    {
        float3 target{0, 1.35f, 0};
        quat rotation{quat(float3(-.18f, .38f, 0))};
        float distance{5.8f}, fov{60}, nearClip{.1f}, orthoHalfHeight{1};
        PhysicalLens lens{};
        int sceneCamera{-1}, lastSceneCamera{-1}, projection{};
        bool operator==(CameraFraming const&) const = default;
        Transform OrbitPose() const
        {
            return {.position = target + rotation * float3(0, 0, distance), .rotation = rotation};
        }
    };
    struct CameraSettings : CameraFraming
    {
        Pipeline pipeline{Pipeline::Raster};
        // A launch override or an unsupported device must not rewrite the authored renderer.
        Optional<Pipeline> documentPipeline;
        // Leaving a scene camera borrows its optics until the orbit lens is edited.
        Optional<PhysicalLens> documentOrbitLens;
        Display display{Display::Rendered};
        uint32_t directChannel{}; // Low byte selects the view, bit 8 inspects sparse directional history.
        bool encodeDebugSrgb{true};
        Array<Display, 3> engineOutputs{};
        float moveSpeed{2};
        SceneCamera ResolveCamera(SceneData const& scene, Transform& pose) const;
        int EffectiveProjection(int requested) const;
        RHIExtent2D extent{};
        RendererConfig config{};
        RendererUBO ubo{};
        GTAOConfig gtao{};
        TAAConfig taa{};
        bool enableGTAO{true}, enableTAA{true}, enableFSR{FOUNDATION_WITH_FSR != 0};
        Postprocess::MotionBlurConfig motionBlur{};
        Postprocess::BloomConfig bloom{};
        Postprocess::CameraMeterConfig meter{};
        // Copied with the view settings so a still uses the look displayed at capture time.
        struct MeteredCamera
        {
            int camera{-2};
            Optional<float> exposure, focus;
        } metered;
        bool enableMotionBlur{}, enableBloom{}, bypassPost{};
        bool enableVignette{}, enableColorGrading{};
        float vignetteIntensity{.35f}, vignetteSmoothness{.65f};
        struct ColorGrading
        {
            float temperature{6500.f}, tint{}, saturation{1.f}, contrast{1.f};
            mat3 channelMixer{1.f};
        } grading;
        Postprocess::UberSettings DisplaySettings() const;
        int matcapIndex{kDefaultMatcap};
        float matcapBrightness{1.f};
        int sdrViewLUT{kDefaultViewLUTSdr}, hdrViewLUT{kDefaultViewLUTHdr};
        int sampleLimit{}, renderSamples{64}, renderSeconds{};
        bool paused{};
        int resolutionPreset{}, resolutionPercent{100}, pendingScale{100};
        int pendingShadowScale = int(config.rasterShadowScalePercent);
        int pendingGIScale = int(config.rasterGIScalePercent);
        int pendingFogScale = int(config.fogRenderScalePercent);
        float exposureOffset{};
        float adaptationHalfLife{.35f}, focusBias{};
        Optional<float> AutofocusDistance() const
        {
            if (!metered.focus)
                return {};
            return std::max(.001f, *metered.focus + focusBias);
        }
    };
} // namespace Editor
