#pragma once
#include "../Renderer.hpp"

namespace Froxel
{
    struct DepthPyramid
    {
        ResourceHandle texture{kInvalidHandle}, sampler{kInvalidHandle};
        uint32_t levels{};
    };

    struct Layout
    {
        FroxelGrid grid;
        uint32_t tileSize;
        uint64_t bytes;
    };

    struct Field
    {
        FroxelPush params;
        ResourceHandle cells, integral, sampler;
        TemporalResourceHandle lighting, gather, visibleSlices;
    };

    struct History
    {
        uint64_t key{};
        uint32_t frame{UINT32_MAX}, samples{};
        float3 sun{}, cameraDirection{};

        FroxelLightingPush Advance(Renderer& renderer, Field const& field, RendererConfig const& config,
                                   RendererUBO const& view, GPUScene const& scene);
    };

    FroxelGrid MakeVisibilityGrid(RHIExtent2D extent, uint32_t tileSize, uint32_t slices, float range);
    Layout FogLayout(RHIDevice const& device, RHIExtent2D extent, FroxelSettings const& settings, bool realtime);
    RHITextureViewDesc View();
    Field Allocate(Renderer* renderer, RendererOutputs const& input, FroxelSettings const& settings, DepthPyramid hiz = {});
    void BindLighting(Renderer* renderer, PassHandle pass, Field const& field);
    void Integrate(Renderer* renderer, ResourceHandle globals, Field field);
    void BindField(Renderer* renderer, PassHandle pass, Field field, RHIPipelineStage stage);
    void Composite(Renderer* renderer, RendererOutputs const& input, RendererOutputs& output, Field field);
} // namespace Froxel
