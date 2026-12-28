#pragma once
#include "../Froxel/Grid.hpp"

struct RasterDrawQueue
{
    RasterQueue id{RasterQueue::Opaque};
    ResourceHandle indices{kInvalidHandle}, counter{kInvalidHandle}, dispatch{kInvalidHandle};

    static RasterDrawQueue Create(Renderer* r, RasterQueue id, StringView label, ResourceHandle reuse = kInvalidHandle);
    void Bind(Renderer* r, PassHandle p, RendererResources const& gpu, ResourceHandle globals,
              ResourceHandle tasks = kInvalidHandle, bool masked = false) const;
    void Draw(Renderer* r, RHICommandList* cmd, bool masked = false) const;
};

struct RasterCullWork
{
    ResourceHandle tasks, counter, dispatch, visibility;

    static RasterCullWork Create(Renderer* r, StringView label);
    void BindInstances(Renderer* r, PassHandle p, RendererResources const& gpu, ResourceHandle globals,
                       uint32_t flags, Froxel::DepthPyramid hiz, RasterQueue queue, bool late = false) const;
    void CullMeshlets(Renderer* r, StringView label, RendererResources const& gpu, ResourceHandle globals,
                      uint32_t flags, Froxel::DepthPyramid hiz, RasterDrawQueue draw) const;
};

struct RasterQueueDesc
{
    RasterQueue id;
    const char* label;
    bool ordered;
    float adaptiveRange{};
};

RasterDrawQueue BuildRasterQueue(Renderer* renderer, RendererUBO* view, RendererResources const& gpu,
                                 ResourceHandle globals, CullFlags flags, Froxel::DepthPyramid hiz,
                                 RasterQueueDesc desc, ResourceHandle depthEvents);
