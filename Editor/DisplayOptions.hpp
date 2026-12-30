#pragma once
#include <Renderer/Renderer.hpp>

namespace Editor
{
    using Pipeline = RendererKind;
    inline bool FisheyeCropped(RendererUBO const& camera)
    {
        if (camera.cameraProjection == camera.displayProjection ||
            camera.displayProjection == to_integer(CameraProjection::Panini))
            return false;
        const float2 lens = camera.displayTanHalfFov;
        return FisheyeAngle(length(float2(lens.x / lens.y, 1.f)), std::atan(lens.y), camera.displayProjection) >
               kMaxFisheyeSourceAngle;
    }
    inline constexpr const char* fisheyeCropHint =
        "Some rays fall outside the perspective view. Reduce the vertical FOV or use Progressive PT for full coverage.";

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

    inline constexpr char const* pipelineNames[] = {"Rasterizer", "Progressive PT", "Realtime PT"};
    struct OutputInfo
    {
        const char* name;
        ViewFlags flag;
        const char* hint{};
    };
    inline const OutputInfo outputs[] = {{"Rendered", 0u},
                                         {"Normals", ViewFlagsBits::Normal},
                                         {"Base color", ViewFlagsBits::BaseColor},
                                         {"World position", ViewFlagsBits::Position},
                                         {"Texture LOD", ViewFlagsBits::TextureLOD},
                                         {"Diffuse", ViewFlagsBits::AOVDiffuse},
                                         {"Specular", ViewFlagsBits::AOVSpecular},
                                         {"NEE-AT coverage", 0u, "Valid samples per tile. Black = 0, red = below threshold, blue to yellow = 1 to 8."},
                                         {"NEE-AT dominant light", 0u, "Color identifies the light with the largest combined weight. Black = no usable feedback."},
                                         {"NEE-AT concentration", 0u, "Dominant light's share of tile weight. Blue to yellow = 0 to 100%. Black = no usable feedback."},
                                         {"Meshlets", ViewFlagsBits::Meshlet},
                                         {"Overdraw", ViewFlagsBits::Overdraw},
                                         {"Light tiles", ViewFlagsBits::LightTiles},
                                         {"Matcap", 0u},
                                         {"SHARC grid", ViewFlagsBits::SHARCGrid},
                                         {"SHARC occupancy", ViewFlagsBits::SHARCOccupancy},
                                         {"SHARC radiance", ViewFlagsBits::SHARCRadiance},
                                         {"RT direct lighting", ViewFlagsBits::EnableRasterRTShadows},
                                         {"RT shadow visibility", ViewFlagsBits::EnableRasterRTShadows},
                                         {"Motion vectors", ViewFlagsBits::BaseColor},
                                         {"Visibility Buffer", ViewFlagsBits::VisibilityBuffer,
                                          "Inspect the winning triangle after depth and coverage tests."},
                                         {"DIRECT denoiser", ViewFlagsBits::EnableRasterRTShadows,
                                          "Inspect DIRECT reconstruction without changing the Rendered output."}};
    static_assert(std::size(outputs) == size_t(Display::Count));
    inline constexpr const char* mipViews[] = {"Requested mip", "Finest resident mip", "Missing detail"};
    inline constexpr struct { const char* name; const char* hint; } visibilityViews[] = {
        {"Triangle ID", "One color per triangle and instance, independent of draw order."},
        {"Instance ID", "One color per pickable instance. Black is background."},
        {"Barycentrics", "Red, green and blue show the perspective-correct weights of the three corners."},
        {"Facing", "Teal marks front faces, orange marks back faces. Culled faces are absent."},
        {"Reactive Mask", "Brighter pixels have a stronger two-bit reactive mask after coverage testing."},
        {"Surface Program", "Blue is Standard, orange is Unlit. Shows the program that resolved each pixel."},
        {"Resolve Writes", "Green = one write. Red = missing, magenta = unexpected or duplicate, black = background."},
    };
    // Same channel order as ECSDirectDebug.
    inline constexpr struct { const char* name; const char* hint; } directViews[] = {
        {"Reconstructed", "Full-resolution direct lighting after reconstruction and material response."},
        {"Diffuse", "Reconstructed diffuse direct radiance at the receiver."},
        {"Specular", "Reconstructed specular direct radiance at the receiver."},
        {"Raw", "Direct radiance averaged over the current frame before filtering."},
        {"Temporal", "Direct lighting before spatial filtering and upsampling."},
        {"Sample status", "Green = observed, including black. Red = missing. Magenta = receiver mismatch."},
        {"Coverage gaps", "Missing or partial coverage after spatial filtering and upsampling. Red = diffuse, cyan = specular."},
        {"Sampling confidence", "Mean light selection probability weighted by visibility and guide support. Zero for resampled candidates."},
        {"Observed confidence", "Squared mean over mean square of per-frame luminance. Red = diffuse, cyan = specular."},
        {"Shading confidence", "Confidence used to adjust temporal and spatial filtering. Red = diffuse, cyan = specular."},
        {"History confidence", "Reprojected history agreement with the current neighborhood. Red = diffuse, cyan = specular."},
        {"History length", "Frames accumulated since history reset, from black to white at 32 frames."},
        {"Relative noise", "Standard deviation over mean luminance. Red = diffuse, cyan = specular. White at 100% for both."},
        {"History rejection", "Green = accepted, gray = reset, violet = motion, blue = offscreen, magenta = ID, red = depth, orange = normal, yellow = roughness, black = no history."},
        {"Luminance variance", "Logarithmic variance of raw direct lighting. Red = diffuse, cyan = specular. White at 255 for both."},
    };

    inline bool SupportsDisplay(Pipeline pipeline, RendererConfig const& config, Display mode, bool rayQueries)
    {
        switch (mode)
        {
        case Display::Diffuse:
        case Display::Specular:
            return pipeline != Pipeline::Raster;
        case Display::MotionVectors:
            return pipeline != Pipeline::Progressive;
        case Display::DirectDenoiser:
        case Display::RTDirect:
        case Display::RTVisibility:
            return pipeline == Pipeline::Raster && rayQueries;
        case Display::NEEATCoverage:
        case Display::NEEATLight:
        case Display::NEEATShare:
            if (pipeline != Pipeline::Raster) return config.ptNEEAT;
            return config.rasterNEEAT && config.EffectiveRasterLocalLightSamples() &&
                   (config.viewFlags & ViewFlagsBits::EnableRasterRTShadows) &&
                   rayQueries;
        case Display::Meshlet:
        case Display::VisibilityBuffer:
        case Display::Overdraw:
        case Display::LightTiles:
        case Display::Matcap:
            return pipeline == Pipeline::Raster;
        case Display::SHARCGrid:
        case Display::SHARCOccupancy:
        case Display::SHARCRadiance:
            return pipeline == Pipeline::Realtime && config.ptSharc;
        default:
            return true;
        }
    }
    inline bool UsesLighting(Display mode)
    {
        return mode == Display::Rendered || mode == Display::Diffuse || mode == Display::Specular ||
            IsNEEATDisplay(mode);
    }

    // Apply the selected preview to a copy. Switching previews must preserve the user's lighting settings.
    inline void ConfigureDisplay(RendererConfig& cfg, RendererUBO& ubo, Pipeline pipeline, Display display,
                                 uint32_t const& directChannel, bool const& tracePaused)
    {
        if (pipeline != Pipeline::Raster)
            cfg.viewFlags = 0u;
        const bool lighting = UsesLighting(display);
        const bool denoiserView = display == Display::DirectDenoiser;
        const bool directView = display == Display::RTDirect || display == Display::RTVisibility;
        if (!lighting)
        {
            // The raw RT outputs should trace the same shadow rays as the rendered view.
            cfg.viewFlags &= directView || denoiserView ? to_integer(kRasterShadowModifiers) : 0u;
            cfg.ptDenoise = false;
            cfg.rasterDenoiser = denoiserView ? RasterDenoiser::DIRECT : RasterDenoiser::Raw;
            if (denoiserView)
                cfg.rasterDirectDebug = &directChannel;
        }
        cfg.ptRenderPaused = &tracePaused;
        cfg.viewFlags |= outputs[int(display)].flag;
        ubo.dbgViewFlags = cfg.viewFlags;
        ubo.energyCompensation = cfg.energyCompensation;
        ubo.dbgMaterialFlags = cfg.materialFlags;
        ubo.ptPrimaryLightVisibility = cfg.ptPrimaryLightVisibility;
        ubo.cameraHistoryFrame = UINT32_MAX;
    }
} // namespace Editor
