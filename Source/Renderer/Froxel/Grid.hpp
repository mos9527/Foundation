#pragma once
#include "../Renderer.hpp"

namespace Froxel
{
    struct Field
    {
        FroxelPush params;
        ResourceHandle cells, integral, sampler;
    };

    FroxelGrid MakeGrid(RHIExtent2D extent, uint32_t tileSize, uint32_t slices, float range);
    RHITextureViewDesc View();
    Field Allocate(Renderer* renderer, RHIExtent2D extent, FroxelSettings const& settings);
    void Integrate(Renderer* renderer, ResourceHandle globals, Field field);
    void BindField(Renderer* renderer, PassHandle pass, Field field, RHIPipelineStage stage);
    void Composite(Renderer* renderer, RendererOutputs const& input, RendererOutputs& output, Field field);
} // namespace Froxel
