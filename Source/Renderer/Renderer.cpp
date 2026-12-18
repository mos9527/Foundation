#include "Renderer.hpp"

RendererResources CreateGPUSceneRendererResources(Renderer* renderer, GPUScene* scene)
{
    CHECK(renderer);
    CHECK(scene);
    RendererResources resources{
        .scene = scene,
        .primitiveBuffer = renderer->ImportResource("Primitive Buffer", scene->GetPrimitiveBuffer()),
        .dynamicPrimitiveBuffer =
            renderer->ImportResource("Dynamic Primitive Buffer", scene->GetDynamicPrimitiveBuffer()),
        .instanceBuffer = renderer->ImportResource("Instance Buffer", scene->GetInstanceBuffer()),
        .previousPoseBuffer = renderer->ImportResource("Previous Instance Poses", scene->GetPreviousPoseBuffer()),
        .materialBuffer = renderer->ImportResource("Material Buffer", scene->GetMaterialBuffer()),
        .lightBuffer = renderer->ImportResource("Light Buffer", scene->GetLightBuffer()),
        .emissiveClusterBuffer =
            renderer->ImportResource("Emissive Cluster Buffer", scene->GetEmissiveClusterBuffer()),
        .lightBVHNodeBuffer = renderer->ImportResource("Light BVH Nodes", scene->GetLightBVHNodeBuffer()),
        .lightBVHLightIndexBuffer =
            renderer->ImportResource("Light BVH Light Indices", scene->GetLightBVHLightIndexBuffer()),
        .lightBVHBitmaskBuffer = renderer->ImportResource("Light BVH Bitmasks", scene->GetLightBVHBitmaskBuffer()),
        .lightBVHNodeIndexBuffer =
            renderer->ImportResource("Light BVH Node Indices", scene->GetLightBVHNodeIndexBuffer()),
        .sobolMatricesBuffer = renderer->ImportResource("Sobol Matrices Buffer", scene->GetSobolMatricesBuffer()),
        .textures2D = scene->GetTexture2DPool(),
        .textures3D = scene->GetTexture3DPool(),
        .texturesCube = scene->GetTextureCubePool(),
        .hasDynamicGeometry = scene->HasDynamicGeometry(),
        .hasDynamicTextures = scene->HasDynamicTextures(),
        .hasCurveGeometry = scene->HasCurveGeometry(),
    };
    resources.reflectionProbeBuffer = renderer->ImportResource("Reflection probes", scene->GetReflectionProbeBuffer());
    if (scene->GetProbeVolumeCount())
    {
        resources.probeVolumeBuffer = renderer->ImportResource("Probe Volumes", scene->GetProbeVolumeBuffer());
        resources.probeSpatial = renderer->ImportResource("Probe spatial data", scene->GetProbeSpatialBuffer());
    }
    if (scene->GetVolumeCount())
        resources.volumeBuffer = renderer->ImportResource("Volume Buffer", scene->GetVolumeBuffer());
    if ((resources.hasDynamicGeometry || resources.hasDynamicTextures) && scene->GetDynamicStagingBuffer())
        resources.dynamicStagingBuffer =
            renderer->ImportResource("Dynamic Primitive Staging", scene->GetDynamicStagingBuffer());
    if (scene->GetTLAS())
        resources.tlas = renderer->ImportResource("Scene TLAS", scene->GetTLAS());
    return resources;
}

void BuildGPUSceneUpdatePass(Renderer* renderer, RendererResources& resources)
{
    CHECK(renderer);
    CHECK(resources.scene);
    if (resources.updatePassScheduled || (!resources.hasDynamicGeometry && !resources.hasDynamicTextures &&
                                          resources.probeVolumeBuffer == kInvalidHandle))
        return;
    resources.updatePassScheduled = true;
    GPUScene* scene = resources.scene;
    if (resources.hasDynamicGeometry)
    {
        renderer->CreatePass(
            "GPUScene Capture Geometry History", RHIDeviceQueueType::Graphics, 0u,
            [=](PassHandle pass, Renderer* r)
            {
                r->MakePassUncullable(pass);
                r->BindShader(pass, RHIShaderStageBits::Compute, "main",
                              r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSCaptureGeometryHistory.spv"));
                r->BindBufferUnordered(pass, resources.dynamicPrimitiveBuffer, RHIPipelineStageBits::ComputeShader,
                                       "dynamicPrimitives");
                r->BindPushConstant(pass, RHIShaderStageBits::Compute, 0, sizeof(GPUScene::HistoryCapture));
            },
            [scene, captures = Vector<GPUScene::HistoryCapture>(GLOBAL_ALLOC)]
            (PassHandle pass, Renderer* r, RHICommandList* cmd) mutable
            {
                scene->PrepareGeometryHistory(captures);
                if (captures.empty())
                    return;
                r->CmdSetPipeline(pass, cmd);
                for (auto const& capture : captures)
                {
                    r->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, 0, capture);
                    uint32_t const count = capture.state == GSGeometryHistoryState::Captured
                        ? std::max(capture.vertexCount, capture.leafCount) : 1u;
                    r->CmdDispatch(pass, cmd, {std::min(count, 65535u * 64u), 1, 1});
                }
            });
    }
    renderer->CreatePass(
        "GPUScene Host Update", RHIDeviceQueueType::Graphics, 0u,
        [=](PassHandle self, Renderer* r)
        {
            if (resources.hasDynamicTextures || resources.probeVolumeBuffer != kInvalidHandle)
            {
                r->MakePassUncullable(self);
                // UploadDynamicTexturesCPU records the layout transitions. Readers of either
                // bindless pool must run after those uploads, including on the first frame.
                if (resources.hasDynamicTextures)
                {
                    r->BindDescriptorSetWrite(self, resources.textures2D->GetDescriptorSetLayout());
                    r->BindDescriptorSetWrite(self, resources.texturesCube->GetDescriptorSetLayout());
                }
                r->BindDescriptorSetWrite(self, resources.textures3D->GetDescriptorSetLayout());
            }
            if (resources.dynamicStagingBuffer != kInvalidHandle)
                r->BindBufferCopySrc(self, resources.dynamicStagingBuffer);
            if (resources.hasDynamicGeometry)
                r->BindBufferCopyDst(self, resources.dynamicPrimitiveBuffer);
        },
        [=](PassHandle, Renderer*, RHICommandList* cmd)
        {
            if (resources.hasDynamicGeometry)
                scene->UploadDynamicGeometryCPU(cmd);
            if (resources.hasDynamicTextures)
                scene->UploadDynamicTexturesCPU(cmd);
            if (resources.probeVolumeBuffer != kInvalidHandle)
                scene->UploadProbeAtlas(cmd);
        });
}

void BuildGPUSceneAccelerationStructureUpdatePass(Renderer* renderer, RendererResources& resources)
{
    CHECK(renderer);
    CHECK(resources.scene);
    if (resources.accelerationStructuresPrepared)
        return;
    renderer->CreatePass(
        "GPUScene Acceleration Structure Update", RHIDeviceQueueType::Compute, 0u,
        [=](PassHandle self, Renderer* r)
        {
            r->BindAccelerationStructureWrite(self, resources.tlas);
            if (resources.hasDynamicGeometry)
                r->BindBufferShaderRead(self, resources.dynamicPrimitiveBuffer,
                                        RHIPipelineStageBits::AccelerationBuild);
        },
        [=](PassHandle, Renderer*, RHICommandList* cmd)
        {
            if (resources.hasDynamicGeometry)
                resources.scene->BuildBLAS(cmd);
            (void)resources.scene->BuildTLAS(cmd, true);
        });
}

void BuildGPUSceneLightBVHRefitPasses(Renderer* renderer, RendererResources& resources, ResourceHandle ubo)
{

    auto* scene = resources.scene;    
    renderer->CreatePass(
        "GPUScene Light BVH Refit Leaves", RHIDeviceQueueType::Compute, 0u,
        [=](PassHandle self, Renderer* r)
        {
            r->BindBufferUniform(self, ubo, RHIPipelineStageBits::ComputeShader, "globalParams");
            r->BindBufferStorageRead(self, resources.lightBuffer, RHIPipelineStageBits::ComputeShader, "lights");
            r->BindBufferUnordered(self, resources.lightBVHNodeBuffer, RHIPipelineStageBits::ComputeShader,
                                   "lightBVHNodes");
            r->BindBufferStorageRead(self, resources.lightBVHLightIndexBuffer, RHIPipelineStageBits::ComputeShader,
                                     "lightBVHLightIndices");
            r->BindBufferStorageRead(self, resources.lightBVHNodeIndexBuffer, RHIPipelineStageBits::ComputeShader,
                                     "gNodeIndices");
            r->BindShader(self, RHIShaderStageBits::Compute, "updateLeafNodes",
                          r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSLightBVHRefit.spv"));
            r->BindPushConstant(self, RHIShaderStageBits::Compute, 0, sizeof(LightBVHRefitPush));
        },
        [=](PassHandle self, Renderer* r, RHICommandList* cmd)
        {
            if (!scene->NeedsLightBVHRefit())
                return;
            uint32_t levels = scene->GetLightBVHRefitLevelCount();
            if (levels == 0u)
                return;
            uint32_t leafLevel = levels - 1u;
            uint32_t count = scene->GetLightBVHRefitLevelNodeCount(leafLevel);
            if (count == 0u)
                return;
            LightBVHRefitPush pc{scene->GetLightBVHFirstNodeIndex() + scene->GetLightBVHRefitLevelOffset(leafLevel),
                                 count};
            r->CmdSetPipeline(self, cmd);
            r->CmdSetPushConstant(self, cmd, RHIShaderStageBits::Compute, 0, pc);
            cmd->Dispatch((count + 255u) / 256u, 1, 1);
        });
    renderer->CreatePass(
        "Light BVH Refit Internals", RHIDeviceQueueType::Compute, 0u,
        [=](PassHandle self, Renderer* r)
        {
            r->BindBufferUniform(self, ubo, RHIPipelineStageBits::ComputeShader, "globalParams");
            r->BindBufferStorageRead(self, resources.lightBuffer, RHIPipelineStageBits::ComputeShader, "lights");
            r->BindBufferUnordered(self, resources.lightBVHNodeBuffer, RHIPipelineStageBits::ComputeShader,
                                   "lightBVHNodes");
            r->BindBufferStorageRead(self, resources.lightBVHLightIndexBuffer, RHIPipelineStageBits::ComputeShader,
                                     "lightBVHLightIndices");
            r->BindBufferStorageRead(self, resources.lightBVHNodeIndexBuffer, RHIPipelineStageBits::ComputeShader,
                                     "gNodeIndices");
            r->BindShader(self, RHIShaderStageBits::Compute, "updateInternalNodes",
                          r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSLightBVHRefit.spv"));
            r->BindPushConstant(self, RHIShaderStageBits::Compute, 0, sizeof(LightBVHRefitPush));
        },
        [=](PassHandle self, Renderer* r, RHICommandList* cmd)
        {
            if (!scene->NeedsLightBVHRefit())
                return;
            uint32_t levels = scene->GetLightBVHRefitLevelCount();
            if (levels < 2u)
                return;
            r->CmdSetPipeline(self, cmd);
            for (int level = static_cast<int>(levels) - 2; level >= 0; --level)
            {
                uint32_t count = scene->GetLightBVHRefitLevelNodeCount(static_cast<uint32_t>(level));
                if (count == 0u)
                    continue;
                LightBVHRefitPush pc{scene->GetLightBVHFirstNodeIndex() +
                                         scene->GetLightBVHRefitLevelOffset(static_cast<uint32_t>(level)),
                                     count};
                r->CmdSetPushConstant(self, cmd, RHIShaderStageBits::Compute, 0, pc);
                cmd->Dispatch((count + 255u) / 256u, 1, 1);
                if (level > 0)
                {
                    cmd->BeginTransition();
                    cmd->SetBufferTransition(
                        scene->GetLightBVHNodeBuffer(),
                        {.srcAccess = RHIResourceAccessBits::ShaderWrite,
                         .dstAccess = RHIResourceAccessBits::ShaderRead | RHIResourceAccessBits::ShaderWrite,
                         .srcStage = RHIPipelineStageBits::ComputeShader,
                         .dstStage = RHIPipelineStageBits::ComputeShader});
                    cmd->EndTransition();
                }
            }
        });
}
