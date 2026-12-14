#include "FogVolume.hpp"
#include <algorithm>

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
    const auto scale = std::clamp(config.fogRenderScalePercent, 1u, 100u);
    const auto scaledSize = [scale](uint32_t size) { return (size * scale + 99u) / 100u; };
    const RHIExtent2D traceExtent{scaledSize(input.extent.x), scaledSize(input.extent.y)};
    const bool scaled = traceExtent.x != input.extent.x || traceExtent.y != input.extent.y;
    // The reduced signal carries transmittance in alpha until composition.
    RHITextureViewDesc const signal{.format = RHIResourceFormat::R16G16B16A16SignedFloat,
                                    .range = RHITextureSubresourceRange::Create()};
    ResourceHandle fogSignal = kInvalidHandle;
    if (scaled)
    {
        fogSignal = renderer->CreateResource("Volume scattering and transmittance",
            RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                           .extent = {traceExtent.x, traceExtent.y, 1}, .format = signal.format});
    }
    constexpr auto stage = RHIPipelineStageBits::ComputeShader;
    RHITextureViewDesc color{.format = input.aovFormat, .range = RHITextureSubresourceRange::Create()};
    auto bindView = [=](PassHandle p, Renderer* r)
    {
        r->BindBufferUniform(p, input.globalUBO, stage, "globalParams");
        r->BindTextureSRV(p, input.depth, "sceneDepth", stage,
                          {.format = RHIResourceFormat::D32SignedFloat,
                           .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
    };
    auto bindComposite = [=](PassHandle p, Renderer* r)
    {
        r->BindTextureSRV(p, input.diffuse, "inputDiffuse", stage, color);
        r->BindTextureSRV(p, input.specular, "inputSpecular", stage, color);
        r->BindTextureUAV(p, outputs.diffuse, "diffuse", stage, color);
        r->BindTextureUAV(p, outputs.specular, "specular", stage, color);
    };
    auto sampler = traceShadows ? renderer->CreateSampler(MakeTextureSamplerDesc(config)) : kInvalidHandle;
    constexpr auto clamp = RHIDeviceSampler::SamplerDesc::AddressMode::ClampToEdge;
    auto fogSampler = renderer->CreateSampler({.addressMode = {.u = clamp, .v = clamp, .w = clamp}});
    renderer->CreatePass(
        scaled ? "Volume single scattering (scaled)" : "Volume single scattering", RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle p, Renderer* r)
        {
            auto shader = traceShadows ? "Data/Shaders/ECSFogVolume.spv" : "Data/Shaders/ECSFogVolume_NoRT.spv";
            if (scaled)
                shader = traceShadows ? "Data/Shaders/ECSFogVolume_Scaled.spv" : "Data/Shaders/ECSFogVolume_NoRT_Scaled.spv";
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
            bindView(p, r);
            r->BindBufferStorageRead(p, scene.lightBuffer, stage, "lights");
            r->BindBufferStorageRead(p, scene.volumeBuffer, stage, "fogInstances");
            r->BindTextureSampler(p, fogSampler, "fogSampler");
            r->BindDescriptorSetRead(p, "gTextures3D", scene.textures3D->GetDescriptorSetLayout());
            if (scaled)
                r->BindTextureUAV(p, fogSignal, "fogSignal", stage, signal);
            else
                bindComposite(p, r);
        },
        [=](PassHandle p, Renderer* r, RHICommandList* cmd)
        {
            r->CmdSetPipeline(p, cmd);
            r->CmdBindDescriptorSet(p, cmd, "gTextures3D", scene.textures3D->GetDescriptorSet());
            if (traceShadows)
                r->CmdBindDescriptorSet(p, cmd, "gTextures2D", scene.textures2D->GetDescriptorSet());
            r->CmdDispatch(p, cmd, {traceExtent.x, traceExtent.y, 1});
        });
    if (scaled)
        renderer->CreatePass(
            "Volume upsample and composite", RHIDeviceQueueType::Graphics, 0,
            [=](PassHandle p, Renderer* r)
            {
                r->BindShader(p, RHIShaderStageBits::Compute, "main",
                              r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSFogVolumeCompose.spv"));
                bindView(p, r);
                r->BindTextureSRV(p, fogSignal, "fogSignal", stage, signal);
                bindComposite(p, r);
            },
            [=](PassHandle p, Renderer* r, RHICommandList* cmd)
            {
                r->CmdSetPipeline(p, cmd);
                r->CmdDispatch(p, cmd, {input.extent.x, input.extent.y, 1});
            });
}
