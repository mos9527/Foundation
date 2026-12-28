#pragma once
#include "../Examples.hpp"

namespace Materials
{
    enum class Program
    {
        Mixed,
        Standard,
        Unlit
    };
    inline constexpr char const* kPrograms[]{"mixed", "standard", "unlit"};
    inline constexpr char const* kSamples[]{"STANDARD", "UNLIT",    "STOCHASTIC",   "DISCARD",
                                            "BLENDED",  "ADDITIVE", "TRANSMISSION", "CUTOUT GLASS"};

    struct Settings
    {
        bool grid{};
        Program program{};
        uint32_t columns{32}, focus{};
        float opacity{.48f}, cutoff{.5f}, roughness{.28f}, light{1}, angle{};
    };

    FExampleOrbitCamera Home(Settings const& s, float aspect);

    struct Scene
    {
        explicit Scene(GPUScene& gpu);
        void Submit(GPUScene& gpu, Settings const& s) const;

        GeometryHandle sphere, bead, plane;
        TextureHandle board, enamel, perforation, glow;
    };

    void CheckMaterials(ExampleVulkanContext& ctx, GPUScene& gpu, Scene const& scene);
    void InspectBins(ExampleVulkanContext& ctx, GPUScene& gpu, Scene const& scene, Settings const& s, RHIExtent2D size,
                     bool stress = false);
} // namespace Materials
