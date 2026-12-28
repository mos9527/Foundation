#include "DrawQueue.hpp"
#include "../Shaders/RasterParams.h"
#include <Resource/GeometryData.h>

// Every possible task lane (including per-instance tail padding) fits below the facing bit.
static_assert(uint64_t(kMaxMeshletTaskWorkCount) * kMeshWorkGroupSize * kMeshletMaxTriangles < kVisibilityBackFace);

namespace
{
    constexpr auto kCompute = RHIPipelineStageBits::ComputeShader;
    constexpr auto kCS = RHIShaderStageBits::Compute;
    using enum RHIBufferUsageBits;

    ResourceHandle Buffer(Renderer* r, String name, size_t size, RHIBufferUsage usage = StorageBuffer)
    {
        return r->CreateResource(std::move(name), RHIBufferDesc{.usage = usage, .size = size});
    }

    void BindHiZ(Renderer* r, PassHandle p, Froxel::DepthPyramid hiz)
    {
        r->BindTextureSampler(p, hiz.sampler, "hizSampler");
        r->BindTextureSRV(p, hiz.texture, "hiz", kCompute,
                          {.format = RHIResourceFormat::R32SignedFloat,
                           .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color, 0, hiz.levels)});
    }
}

RasterDrawQueue RasterDrawQueue::Create(Renderer* r, RasterQueue id, StringView label, ResourceHandle reuse)
{
    using enum RHIBufferUsageBits;
    // Opaque draws use two uint ranges (solid then masked). Ordered queues store one uint2 per meshlet.
    uint32_t ranges = id == RasterQueue::Opaque ? 2 : 1;
    return {id,
            reuse != kInvalidHandle ? reuse : Buffer(r, Format("{} visible meshlets", label), sizeof(uint2) * kMaxMeshletCount),
            Buffer(r, Format("{} meshlet count", label), sizeof(uint32_t) * ranges, StorageBuffer | TransferDestination),
            Buffer(r, Format("{} draw arguments", label), sizeof(MeshletTaskDispatch) * ranges,
                   StorageBuffer | TransferDestination | IndirectBuffer)};
}

void RasterDrawQueue::Bind(Renderer* r, PassHandle p, RendererResources const& gpu, ResourceHandle globals,
                           ResourceHandle tasks, bool masked) const
{
    CHECK((id == RasterQueue::Opaque) == (tasks != kInvalidHandle));
    auto shader = id != RasterQueue::Opaque ? "Data/Shaders/EMSBasic_Queue.spv" :
                  masked ? "Data/Shaders/EMSBasic_Masked.spv" : "Data/Shaders/EMSBasic.spv";
    r->BindShader(p, RHIShaderStageBits::Mesh, "main", r->GetApplication()->ResolveRelativePathBase(shader));
    constexpr auto stage = RHIPipelineStageBits::AllGraphics;
    r->BindBufferUniform(p, globals, stage, "globalParams");
    r->BindBufferStorageRead(p, gpu.primitiveBuffer, stage, "primitive");
    r->BindBufferStorageRead(p, gpu.dynamicPrimitiveBuffer, stage, "dynamicPrimitives");
    r->BindBufferStorageRead(p, gpu.instanceBuffer, stage, "instances");
    if (tasks != kInvalidHandle)
        r->BindBufferStorageRead(p, tasks, stage, "inTasks");
    if (id != RasterQueue::Opaque || masked)
        r->BindBufferStorageRead(p, gpu.materialBuffer, stage, "materials");
    r->BindBufferStorageRead(p, counter, stage, "inMeshletCounter");
    r->BindBufferStorageRead(p, indices, stage, "inMeshletIndices");
    r->BindBufferIndirectRead(p, dispatch);
}

void RasterDrawQueue::Draw(Renderer* r, RHICommandList* cmd, bool masked) const
{
    cmd->DrawMeshTasksIndirect(r->DerefResource(dispatch).Get<RHIBuffer*>(),
                               masked ? sizeof(MeshletTaskDispatch) : 0, 1, sizeof(MeshletTaskDispatch));
}

RasterCullWork RasterCullWork::Create(Renderer* r, StringView label)
{
    using enum RHIBufferUsageBits;
    // Slot zero addresses tasks, slot one addresses compacted instances.
    return {Buffer(r, Format("{} tasks", label), sizeof(MeshletTaskWork) * kMaxMeshletTaskWorkCount),
            Buffer(r, Format("{} task counts", label), 2 * sizeof(uint32_t), StorageBuffer | TransferDestination),
            Buffer(r, Format("{} cull arguments", label), 2 * sizeof(MeshletTaskDispatch),
                   StorageBuffer | TransferDestination | IndirectBuffer),
            Buffer(r, Format("{} visibility", label), sizeof(uint2) * kMaxMeshletTaskWorkCount)};
}

void RasterCullWork::BindInstances(Renderer* r, PassHandle p, RendererResources const& gpu, ResourceHandle globals,
                                   uint32_t flags, Froxel::DepthPyramid hiz, RasterQueue queue, bool late) const
{
    bool opaque = queue == RasterQueue::Opaque;
    auto path = opaque ? "Data/Shaders/ECSCullInstances.spv" : "Data/Shaders/ECSCullInstances_Queue.spv";
    r->BindShader(p, kCS, late ? "post" : "main", r->GetApplication()->ResolveRelativePathBase(path),
                  AsBytes(AsSpan(flags)));
    r->BindBufferUniform(p, globals, kCompute, "globalParams");
    r->BindBufferStorageRead(p, gpu.instanceBuffer, kCompute, "instances");
    r->BindBufferStorageRead(p, gpu.primitiveBuffer, kCompute, "primitive");
    r->BindBufferStorageRead(p, gpu.dynamicPrimitiveBuffer, kCompute, "dynamicPrimitives");
    r->BindBufferUnordered(p, tasks, kCompute, "outTasks");
    r->BindBufferUnordered(p, counter, kCompute, "outTasksCounter");
    r->BindBufferUnordered(p, dispatch, kCompute, "outTasksDispatch");
    if (opaque) r->BindBufferUnordered(p, visibility, kCompute, "visibility");
    BindHiZ(r, p, hiz);
}

void RasterCullWork::CullMeshlets(Renderer* renderer, StringView label, RendererResources const& gpu,
                                  ResourceHandle globals, uint32_t flags, Froxel::DepthPyramid hiz,
                                  RasterDrawQueue draw) const
{
    auto work = *this;
    renderer->CreatePass(
        String(label), RHIDeviceQueueType::Graphics, 0u,
        [=](PassHandle p, Renderer* r)
        {
            bool opaque = draw.id == RasterQueue::Opaque;
            auto path = opaque ? "Data/Shaders/ECSCullMeshlets.spv" : "Data/Shaders/ECSCullMeshlets_Queue.spv";
            r->BindShader(p, kCS, "main", r->GetApplication()->ResolveRelativePathBase(path), AsBytes(AsSpan(flags)));
            r->BindBufferUniform(p, globals, kCompute, "globalParams");
            r->BindBufferIndirectRead(p, work.dispatch);
            r->BindBufferStorageRead(p, gpu.instanceBuffer, kCompute, "instances");
            r->BindBufferStorageRead(p, gpu.primitiveBuffer, kCompute, "primitive");
            r->BindBufferStorageRead(p, work.counter, kCompute, "inTasksCounter");
            r->BindBufferStorageRead(p, work.tasks, kCompute, "inTasks");
            r->BindBufferUnordered(p, work.visibility, kCompute, "visibility");
            if (opaque)
            {
                r->BindBufferUnordered(p, draw.counter, kCompute, "outMeshletCounter");
                r->BindBufferUnordered(p, draw.indices, kCompute, "outMeshletIndices");
                r->BindBufferUnordered(p, draw.dispatch, kCompute, "outMeshletDispatches");
            }
            BindHiZ(r, p, hiz);
        },
        [=](PassHandle p, Renderer* r, RHICommandList* cmd)
        {
            r->CmdSetPipeline(p, cmd);
            cmd->DispatchIndirect(r->DerefResource(work.dispatch).Get<RHIBuffer*>(), 0);
        });
}

RasterDrawQueue BuildRasterQueue(Renderer* renderer, RendererUBO* view, RendererResources const& gpu,
                                 ResourceHandle globals, CullFlags flags, Froxel::DepthPyramid hiz,
                                 RasterQueueDesc desc, ResourceHandle depthEvents)
{
    auto work = RasterCullWork::Create(renderer, desc.label);
    auto draw = RasterDrawQueue::Create(renderer, desc.id, desc.label);
    auto items = Buffer(renderer, Format("{} instances", desc.label), kMaxInstanceCount * sizeof(RasterQueueItem));
    ResourceHandle const clear[]{work.counter, work.dispatch, draw.counter, draw.dispatch, depthEvents};
    renderer->CreatePass(
        Format("{} clear", desc.label), RHIDeviceQueueType::Graphics, 0u,
        [=](PassHandle p, Renderer* r)
        {
            for (auto h : clear) r->BindBufferCopyDst(p, h);
        },
        [=](PassHandle, Renderer* r, RHICommandList* cmd)
        {
            for (auto h : clear) cmd->FillBuffer(r->DerefResource(h).Get<RHIBuffer*>(), 0u);
        });
    renderer->CreatePass(
        Format("{} instance cull", desc.label), RHIDeviceQueueType::Graphics, 0u,
        [=](PassHandle p, Renderer* r)
        {
            work.BindInstances(r, p, gpu, globals, flags, hiz, desc.id);
            r->BindBufferUnordered(p, items, kCompute, "queueItems");
            r->BindBufferUnordered(p, depthEvents, kCompute, "depthEvents");
            r->BindPushConstant(p, kCS, 0, sizeof(RasterQueueCull));
        },
        [=](PassHandle p, Renderer* r, RHICommandList* cmd)
        {
            r->CmdSetPipeline(p, cmd);
            r->CmdSetPushConstant(p, cmd, kCS, 0, RasterQueueCull{uint32_t(desc.id), desc.adaptiveRange});
            r->CmdDispatch(p, cmd, {view->instances.count, 1, 1});
        });
    work.CullMeshlets(renderer, Format("{} meshlet cull", desc.label), gpu, globals, flags, hiz, draw);
    uint32_t const ordered = desc.ordered;
    renderer->CreatePass(
        Format("{} order", desc.label), RHIDeviceQueueType::Graphics, 0u,
        [=](PassHandle p, Renderer* r)
        {
            r->BindShader(p, kCS, "main", r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSQueueOrder.spv"),
                          AsBytes(AsSpan(ordered)));
            r->BindBufferStorageRead(p, work.counter, kCompute, "counters");
            r->BindBufferStorageRead(p, work.visibility, kCompute, "visibility");
            r->BindBufferUnordered(p, items, kCompute, "queueItems");
            r->BindBufferUnordered(p, draw.counter, kCompute, "outMeshletCounter");
            r->BindBufferUnordered(p, draw.dispatch, kCompute, "outMeshletDispatches");
        },
        [=](PassHandle p, Renderer* r, RHICommandList* cmd)
        {
            r->CmdSetPipeline(p, cmd);
            r->CmdDispatch(p, cmd, {view->instances.count, 1, 1});
        });
    renderer->CreatePass(
        Format("{} compact", desc.label), RHIDeviceQueueType::Graphics, 0u,
        [=](PassHandle p, Renderer* r)
        {
            r->BindShader(p, kCS, "main", r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSQueueCompact.spv"),
                          AsBytes(AsSpan(ordered)));
            r->BindBufferIndirectRead(p, work.dispatch);
            r->BindBufferStorageRead(p, work.counter, kCompute, "counters");
            r->BindBufferStorageRead(p, work.visibility, kCompute, "visibility");
            r->BindBufferStorageRead(p, items, kCompute, "queueItems");
            r->BindBufferUnordered(p, draw.indices, kCompute, "outMeshletIndices");
        },
        [=](PassHandle p, Renderer* r, RHICommandList* cmd)
        {
            r->CmdSetPipeline(p, cmd);
            cmd->DispatchIndirect(r->DerefResource(work.dispatch).Get<RHIBuffer*>(), sizeof(MeshletTaskDispatch));
        });
    return draw;
}
