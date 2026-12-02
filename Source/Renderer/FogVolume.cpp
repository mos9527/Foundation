#include "FogVolume.hpp"

void BuildFogVolumePass(Renderer* renderer, RendererResources const& scene, RendererConfig const& config,
                        bool traceShadows, RendererOutputs& outputs)
{
    auto input = outputs;
    RHITextureDesc desc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage |
                            RHITextureUsageBits::TransferSource | RHITextureUsageBits::RenderTarget,
                        .extent = {input.extent.x, input.extent.y, 1},
                        .format = input.aovFormat};
    outputs.diffuse = renderer->CreateResource("Fogged diffuse", desc);
    outputs.specular = renderer->CreateResource("Fogged specular", desc);
    auto sampler = traceShadows ? renderer->CreateSampler(MakeTextureSamplerDesc(config)) : kInvalidHandle;
    constexpr auto clamp = RHIDeviceSampler::SamplerDesc::AddressMode::ClampToEdge;
    auto fogSampler = renderer->CreateSampler({.addressMode = {.u = clamp, .v = clamp, .w = clamp}});
    renderer->CreatePass(
        "Volume single scattering", RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle p, Renderer* r)
        {
            constexpr auto stage = RHIPipelineStageBits::ComputeShader;
            auto shader = traceShadows ? "Data/Shaders/ECSFogVolume.spv" : "Data/Shaders/ECSFogVolume_NoRT.spv";
            r->BindShader(p, RHIShaderStageBits::Compute, "main", r->GetApplication()->ResolveRelativePathBase(shader));
            if (traceShadows)
            {
                r->BindAccelerationStructureSRV(p, scene.tlas, stage, "TLAS");
                r->BindBufferStorageRead(p, scene.instanceBuffer, stage, "instances");
                r->BindBufferStorageRead(p, scene.materialBuffer, stage, "materials");
                r->BindBufferStorageRead(p, scene.primitiveBuffer, stage, "staticPrimitives");
                r->BindBufferStorageRead(p, scene.dynamicPrimitiveBuffer, stage, "dynamicPrimitives");
                r->BindTextureSampler(p, sampler, "materialSampler");
                r->BindDescriptorSetRead(p, "gTextures2D", scene.textures2D->GetDescriptorSetLayout());
            }
            r->BindBufferUniform(p, input.globalUBO, stage, "globalParams");
            r->BindBufferStorageRead(p, scene.lightBuffer, stage, "lights");
            r->BindBufferStorageRead(p, scene.volumeBuffer, stage, "fogInstances");
            r->BindTextureSampler(p, fogSampler, "fogSampler");
            r->BindDescriptorSetRead(p, "gTextures3D", scene.textures3D->GetDescriptorSetLayout());
            r->BindTextureSRV(p, input.depth.Current(), "sceneDepth", stage,
                              {.format = RHIResourceFormat::D32SignedFloat,
                               .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
            RHITextureViewDesc view{.format = input.aovFormat, .range = RHITextureSubresourceRange::Create()};
            r->BindTextureSRV(p, input.diffuse, "inputDiffuse", stage, view);
            r->BindTextureSRV(p, input.specular, "inputSpecular", stage, view);
            r->BindTextureUAV(p, outputs.diffuse, "diffuse", stage, view);
            r->BindTextureUAV(p, outputs.specular, "specular", stage, view);
        },
        [=](PassHandle p, Renderer* r, RHICommandList* cmd)
        {
            r->CmdSetPipeline(p, cmd);
            r->CmdBindDescriptorSet(p, cmd, "gTextures3D", scene.textures3D->GetDescriptorSet());
            if (traceShadows)
                r->CmdBindDescriptorSet(p, cmd, "gTextures2D", scene.textures2D->GetDescriptorSet());
            r->CmdDispatch(p, cmd, {input.extent.x, input.extent.y, 1});
        });
}
