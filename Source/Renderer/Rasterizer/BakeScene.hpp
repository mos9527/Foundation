#pragma once
#include "../Renderer.hpp"

inline void CheckBakeMeshLOD(GPUScene const& scene)
{
    float error;
    CHECK(scene.QueryStaticMeshLOD(error) == GPUScene::Result::Ready);
    CHECK(error == 0.f);
}

// Bindings used by IBakeLighting.h for both probes and lightmaps.
inline void BindBakeScene(Renderer* r, PassHandle pass, RendererResources const& gpu, ResourceHandle ubo)
{
    constexpr auto stage = RHIPipelineStageBits::ComputeShader;
    r->BindBufferUniform(pass, ubo, stage, "globalParams");
    r->BindAccelerationStructureSRV(pass, gpu.tlas, stage, "TLAS");
    r->BindBufferStorageRead(pass, gpu.instanceBuffer, stage, "gInstances");
    r->BindBufferStorageRead(pass, gpu.materialBuffer, stage, "gMaterials");
    r->BindBufferStorageRead(pass, gpu.lightBuffer, stage, "gLights");
    r->BindBufferStorageRead(pass, gpu.emissiveClusterBuffer, stage, "gEmissiveClusters");
    r->BindBufferStorageRead(pass, gpu.lightBVHNodeBuffer, stage, "lightBVHNodes");
    r->BindBufferStorageRead(pass, gpu.lightBVHLightIndexBuffer, stage, "lightBVHLightIndices");
    r->BindBufferStorageRead(pass, gpu.lightBVHBitmaskBuffer, stage, "lightBVHBitmasks");
    r->BindBufferStorageRead(pass, gpu.primitiveBuffer, stage, "gPrimBuffer");
    r->BindBufferStorageRead(pass, gpu.dynamicPrimitiveBuffer, stage, "gDynamicPrimBuffer");
}

// One bake-wide table. The graph runs repeatedly so clear the table only once.
inline ResourceHandle CreateBakeSurfaceCache(Renderer* r, uint32_t slots, uint32_t cacheStride)
{
    auto surfaceCache = r->CreatePersistentResource(
        "Diffuse surface transfer",
        RHIBufferDesc{.usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::TransferDestination,
                      .size = size_t(std::max(1u, slots)) * cacheStride * sizeof(uint32_t)});
    if (slots)
        r->CreatePass(
            "Clear diffuse surface transfer", RHIDeviceQueueType::Graphics, 0,
            [=](PassHandle pass, Renderer* r) { r->BindBufferCopyDst(pass, surfaceCache); },
            [=, initialized = false](PassHandle, Renderer* r, RHICommandList* cmd) mutable
            {
                if (!initialized)
                    cmd->FillBuffer(r->DerefResource(surfaceCache).Get<RHIBuffer*>(), 0u);
                initialized = true;
            });
    return surfaceCache;
}

// One indirect command per round, followed by two alternating active lists.
// The CPU reads back only the header. Even-size submissions end on list zero.
constexpr uint32_t kBakeDispatches = 8;
using GatherCommands = Array<uint3, kBakeDispatches>;
static_assert(kBakeDispatches % 2 == 0 && sizeof(GatherCommands) == 12 * kBakeDispatches);

template <class Gathering>
ResourceHandle CreateBakeQueue(Renderer* r, uint32_t capacity, Gathering gathering)
{
    auto queue = r->CreatePersistentResource(
        "Bake gather queue",
        RHIBufferDesc{.usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::IndirectBuffer |
                          RHIBufferUsageBits::TransferDestination | RHIBufferUsageBits::TransferSource,
                      .size = sizeof(GatherCommands) + 2 * capacity * sizeof(uint32_t)});
    if (capacity)
    {
        // Clear only the argument header. The first list may still be in use.
        r->CreatePass(
            "Reset bake counts", RHIDeviceQueueType::Graphics, 0,
            [=](PassHandle pass, Renderer* r) { r->BindBufferCopyDst(pass, queue); },
            [=](PassHandle, Renderer* r, RHICommandList* cmd)
            {
                if (!gathering())
                    return;
                GatherCommands commands;
                commands.fill(uint3(0, 1, 1));
                cmd->UpdateBuffer(r->DerefResource(queue).Get<RHIBuffer*>(), 0, AsBytes(AsSpan(commands)));
            });
    }
    return queue;
}

template <class Gathering>
ResourceHandle ReadBakeCounts(Renderer* r, ResourceHandle queue, Gathering gathering)
{
    auto counts = r->CreateResource("Bake live counts",
                                    RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Readback,
                                                               .hostAccess = RHIResourceHostAccess::ReadWrite,
                                                               .coherent = true},
                                                  .usage = RHIBufferUsageBits::TransferDestination,
                                                  .size = sizeof(GatherCommands)});
    r->CreatePass(
        "Read bake counts", RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle pass, Renderer* r)
        {
            r->MakePassUncullable(pass);
            r->BindBufferCopySrc(pass, queue);
            r->BindBufferCopyDst(pass, counts);
        },
        [=](PassHandle, Renderer* r, RHICommandList* cmd)
        {
            if (gathering())
                cmd->CopyBuffer(r->DerefResource(queue).Get<RHIBuffer*>(), r->DerefResource(counts).Get<RHIBuffer*>(),
                                {{{.size = sizeof(GatherCommands)}}});
        });
    return counts;
}
