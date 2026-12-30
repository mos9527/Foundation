#pragma once
#include "../Froxel/Grid.hpp"

// Offscreen reference only. The list starts with a uint4 counter, followed by
// pairs of uint4(pixel, view depth bits, material, triangle) and float4(RGB, alpha).
// Negative alpha denotes additive light with coverage abs(alpha).
struct RasterTransparencyCapture
{
    uint32_t capacity{};
    ResourceHandle fragments{}, backgroundDiffuse{}, backgroundSpecular{}, attenuation{};
    bool grid{};
    size_t Bytes() const { return 16u + size_t(capacity) * 32; }
};

void BuildRasterLayers(Renderer* renderer, RendererUBO* globals, RendererResources const& gpu,
                       RendererConfig const& cfg, uint32_t queues, bool shadows, Froxel::Field fog,
                       ResourceHandle lutSampler, ResourceHandle reflectionSampler, Froxel::DepthPyramid hiz,
                       RendererOutputs& out, ResourceHandle* sceneColor);
