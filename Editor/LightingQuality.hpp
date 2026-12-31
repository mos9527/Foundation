#pragma once
#include <Bindings/ImGui.hpp>
#include <Renderer/Renderer.hpp>

namespace Editor
{
    inline bool RasterLocalLightSamples(uint32_t& samples)
    {
        constexpr uint32_t counts[] = {1, 2, 4, 0};
        int mode = 0;
        for (int i = 0; i < IM_ARRAYSIZE(counts); ++i)
            if (counts[i] == samples) mode = i;
        bool changed = ImGui::Combo("##localLightSamples", &mode, "1 spp\0" "2 spp\0" "4 spp\0Tiled reference\0");
        if (changed) samples = counts[mode];
        ImGui::SetItemTooltip("Directional and local lights share this many visibility samples per shadow texel. "
                              "Tiled reference evaluates punctual lights and samples one extended emitter.");
        return changed;
    }

    inline bool RasterLightSequence(bool& stbn)
    {
        int mode = int(stbn);
        bool changed = ImGui::Combo("##lightSequence", &mode, "PCG\0STBN\0");
        if (changed) stbn = mode != 0;
        ImGui::SetItemTooltip("Sample light IDs and emitter directions with PCG or spatiotemporal blue noise.");
        return changed;
    }

    inline bool RasterDenoiserCombo(RendererConfig& cfg, bool screenGI)
    {
        using enum RasterDenoiser;
        constexpr const char* modes[]{"Auto", "Raw", "RELAX", "DIRECT"};
        const auto selected = cfg.rasterDenoiser;
        const auto effective = cfg.EffectiveRasterDenoiser(screenGI, FOUNDATION_WITH_NRD);
        const char* label = modes[uint32_t(selected)];
        if (selected == Auto)
            label = effective == DIRECT ? "Auto (DIRECT)" : effective == RELAX ? "Auto (RELAX)" : "Auto (Raw)";
        else if (selected != effective)
            label = "RELAX unavailable (Raw)";
        if (ImGui::BeginCombo("##rasterDenoiser", label))
        {
            for (auto mode : {Auto, Raw, RELAX, DIRECT})
            {
                if (mode == RELAX && !FOUNDATION_WITH_NRD) continue;
                if (ImGui::Selectable(modes[uint32_t(mode)], selected == mode))
                    cfg.rasterDenoiser = mode;
                if (mode == selected) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("Auto uses DIRECT for RT shadows alone. Active screen-space reflections or GI "
                              "select combined RELAX when available.");
        return cfg.rasterDenoiser != selected;
    }

    struct PathPreset
    {
        const char* name;
        uint32_t bounces;
        float fireflyClamp;
    };
    inline constexpr PathPreset pathPresets[] = {
        {"Direct", 0, 1.f}, {"Fast", 8, 1.f}, {"Full", 32, 1.f}, {"Uber", 100, 100.f}
    };

    inline int CurrentPathPreset(const RendererUBO& ubo)
    {
        for (int i = 0; i < IM_ARRAYSIZE(pathPresets); ++i)
            if (ubo.ptMaxBounces == pathPresets[i].bounces && ubo.ptFireflyClamp == pathPresets[i].fireflyClamp)
                return i;
        return -1;
    }

    namespace RasterLighting
    {
        struct Quality
        {
            // A zero resolution disables that effect. SSR and SSGI share their trace grid.
            uint32_t shadows{}, ssr{}, ssgi{}, localLightSamples{}, diffuseSamples{};
            bool gtao{true}, fsr{FOUNDATION_WITH_FSR != 0};
            RasterDenoiser denoiser{RasterDenoiser::Auto};
            bool hardShadows{}, sunOnly{};
            bool operator==(Quality const&) const = default;
        };
        struct Preset { const char* name; Quality quality; bool bilinearUpsampling{}; };
        inline constexpr Preset presets[] = {
            {.name = "Basic",
             .quality = {.shadows = 0, .ssr = 0, .ssgi = 0, .localLightSamples = 0, .diffuseSamples = 0,
                         .gtao = false, .fsr = false, .denoiser = RasterDenoiser::Raw, .hardShadows = false},
             .bilinearUpsampling = true},
            {.name = "Low",
             .quality = {.shadows = 100, .ssr = 0, .ssgi = 0, .localLightSamples = 0, .diffuseSamples = 0,
                         .gtao = true, .fsr = false, .denoiser = RasterDenoiser::Raw, .hardShadows = true, .sunOnly = true},
             .bilinearUpsampling = true},
            {.name = "Balanced",
             .quality = {.shadows = 50, .ssr = 0, .ssgi = 0, .localLightSamples = 2, .diffuseSamples = 0,
                         .gtao = true, .fsr = FOUNDATION_WITH_FSR != 0,
                         .hardShadows = false},
             .bilinearUpsampling = false},
            {.name = "High",
             .quality = {.shadows = 50, .ssr = 50, .ssgi = 0, .localLightSamples = 2, .diffuseSamples = 0,
                         .gtao = true, .fsr = FOUNDATION_WITH_FSR != 0,
                         .hardShadows = false},
             .bilinearUpsampling = false},
            {.name = "Extreme",
             .quality = {.shadows = 50, .ssr = 50, .ssgi = 50, .localLightSamples = 2, .diffuseSamples = 2,
                         .gtao = true, .fsr = FOUNDATION_WITH_FSR != 0,
                         .hardShadows = false},
             .bilinearUpsampling = false},
            {.name = "Ultra",
             .quality = {.shadows = 100, .ssr = 100, .ssgi = 100, .localLightSamples = 0, .diffuseSamples = 8,
                         .gtao = true, .fsr = FOUNDATION_WITH_FSR != 0,
                         .hardShadows = false},
             .bilinearUpsampling = false},
        };
    }

    inline const RasterLighting::Preset* CurrentRasterPreset(const auto& view)
    {
        using namespace RasterLighting;
        using enum ViewFlagsBits;
        constexpr auto shadows = EnableRasterRTShadows;
        constexpr auto reflections = EnableRasterRTScreenReflections;
        const auto& cfg = view.config;
        const bool rt = cfg.viewFlags & shadows;
        const bool ssr = cfg.viewFlags & reflections;
        const bool ssgi = cfg.viewFlags & EnableRasterRTScreenIndirect;
        Quality active{rt ? cfg.rasterShadowScalePercent : 0, ssr ? cfg.rasterGIScalePercent : 0,
                       ssgi ? cfg.rasterGIScalePercent : 0,
                       rt ? cfg.EffectiveRasterLocalLightSamples() : 0, ssgi ? cfg.rasterIndirectSamples : 0,
                       view.enableGTAO, view.enableFSR,
                       rt || ssr || ssgi ? cfg.rasterDenoiser : RasterDenoiser::Raw,
                       rt && (cfg.viewFlags & ForceRasterHardShadows), rt && (cfg.viewFlags & RasterSunOnlyShadows)};
        const bool separateDirect = cfg.EffectiveRasterDenoiser(ssr || ssgi, FOUNDATION_WITH_NRD) == RasterDenoiser::DIRECT;
        const auto scale = std::max({separateDirect ? 0u : active.shadows, active.ssr, active.ssgi});
        const bool upsampling = scale > 0 && scale < 100;
        if ((!active.localLightSamples || cfg.rasterLightSTBN) && !cfg.probeExactVisibility &&
            (!ssr || cfg.rasterReflectionStrength > 0) &&
            (!ssgi || cfg.rasterIndirectStrength > 0))
            for (auto const& preset : presets)
                if (active == preset.quality && (!upsampling || cfg.rasterBilinearUpsampling == preset.bilinearUpsampling))
                    return &preset;
        return nullptr;
    }

    inline const char* RenderPresetName(const auto& view)
    {
        if (view.pipeline == RendererKind::Raster)
        {
            auto* preset = CurrentRasterPreset(view);
            return preset ? preset->name : "Custom";
        }
        int preset = CurrentPathPreset(view.ubo);
        return preset < 0 ? "Custom" : pathPresets[preset].name;
    }

    inline void RasterLightingQuality(auto& view)
    {
        using enum ViewFlagsBits;
        constexpr auto shadows = EnableRasterRTShadows;
        constexpr auto reflections = EnableRasterRTScreenReflections;
        auto& cfg = view.config;
        const auto* current = CurrentRasterPreset(view);
        if (ImGui::BeginCombo("##lightingQuality", current ? current->name : "Custom"))
        {
            for (auto const& preset : RasterLighting::presets)
            {
                bool selected = current == &preset;
                if (ImGui::Selectable(preset.name, selected))
                {
                    auto const& q = preset.quality;
                    cfg.viewFlags &= ~(kRasterRTFeatures | kRasterShadowModifiers);
                    cfg.probeExactVisibility = false;
                    cfg.rasterRelaxIterations = RendererConfig{}.rasterRelaxIterations;
                    cfg.froxel.historyMissSamples = FroxelSettings{}.historyMissSamples;
                    cfg.rasterBilinearUpsampling = preset.bilinearUpsampling;
                    view.enableGTAO = q.gtao;
                    view.enableFSR = q.fsr;
                    if (q.shadows || q.ssr || q.ssgi)
                        cfg.rasterDenoiser = q.denoiser;
                    if (q.shadows)
                    {
                        cfg.viewFlags |= shadows;
                        if (q.hardShadows) cfg.viewFlags |= ForceRasterHardShadows;
                        cfg.rasterShadowScalePercent = q.shadows;
                        if (q.sunOnly) cfg.viewFlags |= RasterSunOnlyShadows;
                        else
                        {
                            cfg.rasterLocalLightSamples = q.localLightSamples;
                            if (q.localLightSamples) cfg.rasterLightSTBN = true;
                        }
                    }
                    if (q.ssr)
                    {
                        cfg.viewFlags |= reflections;
                        cfg.rasterGIScalePercent = q.ssr;
                        if (cfg.rasterReflectionStrength == 0) cfg.rasterReflectionStrength = 1;
                    }
                    if (q.ssgi)
                    {
                        cfg.viewFlags |= EnableRasterRTScreenIndirect;
                        cfg.rasterGIScalePercent = q.ssgi;
                        cfg.rasterIndirectSamples = q.diffuseSamples;
                        if (cfg.rasterIndirectStrength == 0) cfg.rasterIndirectStrength = 1;
                    }
                    view.rebuild = true;
                }
                if (selected) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
    }
} // namespace Editor
