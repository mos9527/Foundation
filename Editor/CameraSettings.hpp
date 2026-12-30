#pragma once
#include <Renderer/Postprocess.hpp>
#include <Renderer/Rasterizer/GTAO.hpp>
#include <Renderer/Rasterizer/TAA.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>
#include "DisplayOptions.hpp"
#include "Tables/Matcaps.hpp"
#include "ViewLUTs.hpp"
#include "Scene.hpp"

namespace Editor
{
    inline constexpr int kMinRenderScale = 25, kMaxRenderScale = 200;
    struct ViewExtents
    {
        RHIExtent2D render, display;
    };

    struct ViewportResolution
    {
        const char* label;
        RHIExtent2D extent;
    };
    inline constexpr ViewportResolution viewportResolutions[] = {
        {"Preview", {}}, {"HD (1280 x 720)", {1280, 720}}, {"FHD (1920 x 1080)", {1920, 1080}},
        {"QHD (2560 x 1440)", {2560, 1440}}, {"UHD (3840 x 2160)", {3840, 2160}}};
    struct CameraFlight
    {
        double boostSeconds{};
        float3 direction{0};

        float3 Displacement(float3 input, float speed, bool shift, float deltaTime)
        {
            const bool moving = input != float3(0);
            if (moving)
            {
                // Keep the last world direction while coasting. Reverse input starts at base speed.
                const float3 heading = normalize(input);
                if (dot(heading, direction) < -.5f)
                    boostSeconds = 0;
                direction = heading;
            }

            // Run the boost curve backwards on release, halving speed every 40 ms.
            constexpr double doublingTime = .5, maxTime = 4., brakeTime = .32;
            const double dt = std::min(deltaTime, .1f);
            const double rate = moving && shift ? 1. : -maxTime / brakeTime;
            const double next = std::clamp(boostSeconds + rate * dt, 0., maxTime);
            const double ramp = (next - boostSeconds) / rate;
            const double start = std::exp2(boostSeconds / doublingTime);
            boostSeconds = next;
            const double end = std::exp2(boostSeconds / doublingTime);

            // Integrate through either speed limit. Only the excess over base speed carries past key-up.
            const double travel = (end - start) * doublingTime / (rate * std::numbers::ln2) + end * (dt - ramp);
            return direction * float(speed * (moving ? travel : travel - dt));
        }
    };
    inline bool SetSceneCameraProjection(SceneCamera& camera, int projection)
    {
        if (camera.projection == projection)
            return false;
        camera.projection = projection;
        if (camera.fov <= 0.f)
            camera.fov = radians(60.f);
        if (projection == int(CameraProjection::Perspective) && camera.fov >= pi<float>())
            camera.fov = radians(179.f);
        if (projection == int(CameraProjection::Orthographic))
        {
            // Perspective imports can omit both orthographic extents and the far plane.
            // Match the framing at the focus distance on first use, then keep the edited size.
            const float focus = camera.lens.focus > 0.f ? camera.lens.focus : PhysicalLens{}.focus;
            if (camera.orthoHalfSize.y <= 0.f)
                camera.orthoHalfSize.y = focus * std::tan(.5f * std::min(camera.fov, radians(179.f)));
            if (camera.farClip <= camera.nearClip)
                camera.farClip = std::max(1000.f, 64.f * std::max(camera.nearClip, focus));
        }
        return true;
    }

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
        uint32_t directChannel{};
        bool encodeDebugSrgb{true};
        Array<Display, 3> engineOutputs{};
        float moveSpeed{2};
        float blasLODError{}; // Shared across viewports, persisted with the scene render settings.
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
        void InheritSceneView(SceneData const& scene)
        {
            if (unsigned(scene.sdrViewLUT) < kViewLUTSdrCount)
                sdrViewLUT = scene.sdrViewLUT;
        }
        int sampleLimit{}, renderSamples{64}, renderSeconds{};
        bool paused{};
        int resolutionPreset{}, resolutionPercent{100}, pendingScale{100};
        ViewExtents Resolution(RHIExtent2D base, bool fsr, bool still) const
        {
            // Still images ignore preview reductions but keep supersampling.
            const int percent = still ? std::max(100, resolutionPercent) : resolutionPercent;
            auto render = glm::max(base * uint32_t(percent) / 100u, RHIExtent2D(1));
            if (fsr)
                render = glm::max(render, RHIExtent2D(16)); // Match the rasterizer on narrow docks.
            if (percent > 100)
                return {render, base};
            // Below 100% the UI stretches non-FSR previews.
            return {render, fsr ? glm::max(render, base) : render};
        }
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
