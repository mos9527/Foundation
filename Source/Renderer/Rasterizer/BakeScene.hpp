#pragma once
#include "../Renderer.hpp"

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
