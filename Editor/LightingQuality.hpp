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
        ImGui::SetItemTooltip("Local visibility samples per shadow texel. Each directional light is evaluated once.");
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

    inline void RasterLightingQuality(auto& view)
    {
        using enum ViewFlagsBits;
        constexpr auto shadows = EnableRasterRTShadows;
        constexpr auto reflections = EnableRasterRTScreenReflections;
        struct Quality
        {
            // A zero resolution disables that effect. SSR and SSGI share their trace grid.
            uint32_t shadows{}, ssr{}, ssgi{}, localLightSamples{}, diffuseSamples{};
            bool gtao{true}, fsr{FOUNDATION_WITH_FSR != 0}, denoise{FOUNDATION_WITH_NRD != 0};
            bool hardShadows{}, sunOnly{};
            bool operator==(Quality const&) const = default;
        };
        struct Preset { const char* name; Quality quality; bool bilinearUpsampling{}; };
        static constexpr Preset presets[] = {
            {.name = "Basic",
             .quality = {.shadows = 0, .ssr = 0, .ssgi = 0, .localLightSamples = 0, .diffuseSamples = 0,
                         .gtao = false, .fsr = false, .denoise = false, .hardShadows = false},
             .bilinearUpsampling = true},
            {.name = "Low",
             .quality = {.shadows = 100, .ssr = 0, .ssgi = 0, .localLightSamples = 0, .diffuseSamples = 0,
                         .gtao = false, .fsr = false, .denoise = false, .hardShadows = true, .sunOnly = true},
             .bilinearUpsampling = true},
            {.name = "Balanced",
             .quality = {.shadows = 50, .ssr = 50, .ssgi = 0, .localLightSamples = 2, .diffuseSamples = 0,
                         .gtao = true, .fsr = FOUNDATION_WITH_FSR != 0, .denoise = FOUNDATION_WITH_NRD != 0,
                         .hardShadows = false},
             .bilinearUpsampling = false},
            {.name = "High",
             .quality = {.shadows = 50, .ssr = 50, .ssgi = 50, .localLightSamples = 2, .diffuseSamples = 2,
                         .gtao = true, .fsr = FOUNDATION_WITH_FSR != 0, .denoise = FOUNDATION_WITH_NRD != 0,
                         .hardShadows = false},
             .bilinearUpsampling = false},
            {.name = "Extreme",
             .quality = {.shadows = 50, .ssr = 50, .ssgi = 50, .localLightSamples = 2, .diffuseSamples = 2,
                         .gtao = true, .fsr = FOUNDATION_WITH_FSR != 0, .denoise = FOUNDATION_WITH_NRD != 0,
                         .hardShadows = false},
             .bilinearUpsampling = false},
            {.name = "Ultra",
             .quality = {.shadows = 100, .ssr = 100, .ssgi = 100, .localLightSamples = 0, .diffuseSamples = 8,
                         .gtao = true, .fsr = FOUNDATION_WITH_FSR != 0, .denoise = FOUNDATION_WITH_NRD != 0,
                         .hardShadows = false},
             .bilinearUpsampling = false},
        };
        auto& cfg = view.config;
        const bool rt = cfg.viewFlags & shadows;
        const bool ssr = cfg.viewFlags & reflections;
        const bool ssgi = cfg.viewFlags & EnableRasterRTScreenIndirect;
        Quality active{rt ? cfg.rasterShadowScalePercent : 0, ssr ? cfg.rasterGIScalePercent : 0,
                       ssgi ? cfg.rasterGIScalePercent : 0,
                       rt ? cfg.EffectiveRasterLocalLightSamples() : 0, ssgi ? cfg.rasterIndirectSamples : 0,
                       view.enableGTAO, view.enableFSR,
                       ((FOUNDATION_WITH_NRD && (rt || ssr || ssgi)) || (rt && cfg.rasterNativeDirect)) && cfg.rasterDenoise,
                       rt && (cfg.viewFlags & ForceRasterHardShadows), rt && (cfg.viewFlags & RasterSunOnlyShadows)};
        const auto scale = std::max({active.shadows, active.ssr, active.ssgi});
        const bool upsampling = scale > 0 && scale < 100;
        const Preset* current = nullptr;
        if ((!active.localLightSamples || cfg.rasterLightSTBN) && !cfg.probeExactVisibility &&
            (!ssr || cfg.rasterReflectionStrength > 0) &&
            (!ssgi || cfg.rasterIndirectStrength > 0))
            for (auto const& preset : presets)
                if (active == preset.quality && (!upsampling || cfg.rasterBilinearUpsampling == preset.bilinearUpsampling))
                {
                    // High and Extreme share settings. Prefer the user's choice, defaulting to Extreme.
                    current = &preset;
                    if (view.lastLightingPreset == preset.name) break;
                }
        if (ImGui::BeginCombo("##lightingQuality", current ? current->name : "Custom"))
        {
            for (auto const& preset : presets)
            {
                bool selected = current == &preset;
                if (ImGui::Selectable(preset.name, selected) && !selected)
                {
                    auto const& q = preset.quality;
                    view.lastLightingPreset = preset.name;
                    if (current && current->quality == q) continue;
                    cfg.viewFlags &= ~(kRasterRTFeatures | kRasterShadowModifiers);
                    cfg.probeExactVisibility = false;
                    cfg.rasterBilinearUpsampling = preset.bilinearUpsampling;
                    view.enableGTAO = q.gtao;
                    view.enableFSR = q.fsr;
                    if (q.shadows || q.ssr || q.ssgi)
                        cfg.rasterDenoise = q.denoise;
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
