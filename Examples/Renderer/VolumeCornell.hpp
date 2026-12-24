#pragma once
#include "Examples.hpp"

namespace VolumeExample
{
    enum class Preset : uint32_t
    {
        Mixed,
        Bounce,
        Emitter,
        Glow,
        Count
    };
    inline constexpr const char* kPresets[]{"Mixed lighting", "Wall bounce", "Mesh emitter", "Glowing fog"};
    inline constexpr const char* kPresetArgs[]{"mixed", "bounce", "emitter", "glow"};

    struct BakeQuality
    {
        uint32_t axisProbes, maxProbes, levels, samples, bounces;
    };
    inline constexpr BakeQuality kHighBake{19, 20480, 2, 32768, 6};
    inline constexpr BakeQuality kFastBake{10, 2400, 1, 4096, 4};

    struct Cornell
    {
        GeometryHandle box, pane;
        Preset preset{};
        uint32_t lamps{};
        BakeQuality quality{kHighBake};
        bool blocker{true}, lights{true}, bake{true}, panes{};
        GSAlphaMode alphaMode{GSAlphaMode::Stochastic};
        String load, save;

        // Only the static room is baked. Animated density and the optional
        // transparent panes are consumers and do not invalidate the field.
        String Prepare(ExampleVulkanContext& ctx, GPUScene& gpu, bool raster);
        void Submit(GPUScene& gpu, Span<const GSVolume> fog) const;
        void TransparencyControls(ExampleInputState& input, RendererConfig& cfg);
        bool HasField() const { return active.handle.IsValid(); }
        String FieldLabel() const { return Format("APV     {} probes x {} paths", active.probes, active.paths); }

    private:
        void Commit(GPUScene& gpu, Span<const GSVolume> fog, ProbeVolumeHandle probes, bool glass) const;
        struct Field
        {
            ProbeVolumeHandle handle{};
            uint32_t probes{}, paths{};
        };
        Array<Field, 2 * uint32_t(Preset::Count)> cached{};
        Field active{};
    };
} // namespace VolumeExample
