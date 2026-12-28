#pragma once
#include "../Rasterizer.hpp"
#include "../Shaders/MaterialBins.h"

inline constexpr auto kGBufferNormalFormat = RHIResourceFormat::A2B10G10R10Unorm;

struct RasterMaterialPass
{
    RHIExtent2D extent;
    ResourceHandle globals, visibility, tasks, sampler;
    ResourceHandle base, normal, emission, instanceID;
    RHIResourceFormat emissionFormat;
    ResourceHandle counts; // Cleared alongside the meshlet counters. Invalid for raw visibility views.
    uint32_t flags;
    bool debug;
};

void BuildMaterialPasses(Renderer* renderer, RendererResources const& gpu, RasterMaterialPass pass,
                         RasterMaterialCapture* capture);
