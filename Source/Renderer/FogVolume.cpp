#include "FogVolume.hpp"
#include <algorithm>
#include <cmath>

// Support points of the transformed unit box against the view planes. Include both
// jittered and stable rays, and keep perspective fog between the eye and zNear.
void CullFogVolumes(RendererUBO& view, GPUScene const& scene, float range, float startDistance)
{
    auto outside = [](float4 plane)
    {
        return plane.w + std::max(plane.x, 0.f) + std::max(plane.y, 0.f) + std::max(plane.z, 0.f) < -1e-5f;
    };
    if (range > 0)
        range = std::clamp(range, .01f, 1e5f);
    const float origin = view.cameraProjection == uint32_t(CameraProjection::Orthographic) ? view.zNear : 0.f;
    const float start = origin + (range > 0 && std::isfinite(startDistance)
        ? std::clamp(startDistance, 0.f, FroxelSettings::MaxStart(range)) : 0.f);
    std::fill_n(view.fogViewMask, std::size(view.fogViewMask), 0u);
    auto const count = std::min(scene.GetVolumeCount(), uint32_t(std::size(view.fogViewMask)) * 32u);
    for (uint32_t i = 0; i < count; ++i)
    {
        auto const box = view.view * scene.GetVolume(i).TextureToWorld();
        auto const z = -glm::transpose(box)[2];
        if (outside(z - float4(0, 0, 0, start)) || (range > 0 && outside(float4(0, 0, 0, origin + range) - z)))
            continue;
        auto const clip = glm::transpose(view.proj * box);
        auto x = clip[3] * (1.f + std::abs(view.rasterJitterNDC.x));
        auto y = clip[3] * (1.f + std::abs(view.rasterJitterNDC.y));
        if (!outside(x + clip[0]) && !outside(x - clip[0]) && !outside(y + clip[1]) && !outside(y - clip[1]))
            view.fogViewMask[i / 32] |= 1u << (i % 32);
    }
}

void AllocateFogOutputs(Renderer* renderer, RendererOutputs& outputs)
{
    RHITextureDesc desc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage |
                            RHITextureUsageBits::TransferSource | RHITextureUsageBits::RenderTarget,
                        .extent = {outputs.extent.x, outputs.extent.y, 1},
                        .format = outputs.aovFormat};
    outputs.diffuse = renderer->CreateResource("Fogged diffuse", desc);
    outputs.specular = renderer->CreateResource("Fogged specular", desc);
}

void BuildFogVolumePass(Renderer* renderer, RendererUBO const* globals, RendererResources const& scene,
                        RendererConfig const& config, bool traceShadows, RendererOutputs& outputs,
                        Froxel::DepthPyramid hiz, Froxel::Field* surfaceFog, FogComposite composite)
{
    auto input = outputs;
    if (composite == FogComposite::Standalone)
        AllocateFogOutputs(renderer, outputs);
    else
        CHECK(surfaceFog);
    const auto scale = std::clamp(config.fogRenderScalePercent, 1u, 100u);
    const auto scaledSize = [scale](uint32_t size) { return (size * scale + 99u) / 100u; };
    const RHIExtent2D traceExtent{scaledSize(input.extent.x), scaledSize(input.extent.y)};
    const bool grid = config.froxel.enabled || surfaceFog;
    const bool lightBVH = grid && input.kind == RendererKind::Raster && RasterFogUsesLightBVH(config);
    const bool probes = grid && config.froxel.probeLighting && !config.froxel.slab &&
        input.kind == RendererKind::Raster && scene.probeVolumeBuffer != kInvalidHandle;
    const auto field = grid ? Froxel::Allocate(renderer, input, config.froxel, hiz) : Froxel::Field{};
    if (surfaceFog)
        *surfaceFog = field;
    const bool scaled = !grid && (traceExtent.x != input.extent.x || traceExtent.y != input.extent.y);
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
        probes ? "Froxel lighting with APV"
            : grid         ? "Froxel lighting"
            : scaled ? "Volume single scattering (scaled)"
                     : "Volume single scattering",
        RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle p, Renderer* r)
        {
            auto shader = grid ? Format("Data/Shaders/ECSFroxelLight{}{}{}.spv", lightBVH ? "_BVH" : "",
                                        probes ? "_APV" : "", traceShadows ? "" : "_NoRT")
                               : Format("Data/Shaders/ECSFogVolume{}{}.spv", traceShadows ? "" : "_NoRT",
                                        scaled ? "_Scaled" : "");
            // Specialize the light loop so All lights pays no sampling overhead
            // and Sun Only can discard finite emitter code entirely.
            r->BindShader(p, RHIShaderStageBits::Compute, "main", r->GetApplication()->ResolveRelativePathBase(shader),
                          grid ? AsBytes(AsSpan(field.params.lighting)) : Span<const char>{});
            if (lightBVH)
            {
                r->BindBufferStorageRead(p, scene.lightBVHNodeBuffer, stage, "lightBVHNodes");
                r->BindBufferStorageRead(p, scene.lightBVHLightIndexBuffer, stage, "lightBVHLightIndices");
            }
            if (probes)
            {
                // The surface pass publishes the same probe atlas. Its bindless
                // 3D set and the clamp sampler are already needed for density.
                r->BindBufferStorageRead(p, scene.probeSpatial, stage, "spatial");
                r->BindBufferStorageRead(p, scene.probeVolumeBuffer, stage, "volumes");
                r->BindTextureSampler(p, fogSampler, "probeSampler");
            }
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
            if (grid)
            {
                r->BindBufferUniform(p, input.globalUBO, stage, "globalParams");
                Froxel::BindLighting(r, p, field);
            }
            else
                bindView(p, r);
            r->BindBufferStorageRead(p, scene.lightBuffer, stage, "lights");
            r->BindBufferStorageRead(p, scene.volumeBuffer, stage, "fogInstances");
            r->BindTextureSampler(p, fogSampler, "fogSampler");
            r->BindDescriptorSetRead(p, "gTextures3D", scene.textures3D->GetDescriptorSetLayout());
            if (scaled)
                r->BindTextureUAV(p, fogSignal, "fogSignal", stage, signal);
            else if (!grid)
                bindComposite(p, r);
        },
        [=, history = Froxel::History{}](PassHandle p, Renderer* r, RHICommandList* cmd) mutable
        {
            if (probes && !scene.updatePassScheduled && !scene.accelerationStructuresPrepared)
                scene.scene->UploadProbeAtlas(cmd);
            r->CmdSetPipeline(p, cmd);
            r->CmdBindDescriptorSet(p, cmd, "gTextures3D", scene.textures3D->GetDescriptorSet());
            if (traceShadows)
                r->CmdBindDescriptorSet(p, cmd, "gTextures2D", scene.textures2D->GetDescriptorSet());
            if (grid)
            {
                auto const& g = field.params.grid;
                auto push = history.Advance(*r, field, config, *globals, *scene.scene);
                r->CmdSetPushConstant(p, cmd, RHIShaderStageBits::Compute, 0, push);
                r->CmdDispatch(p, cmd, {g.width, g.height, g.slices});
            }
            else
                r->CmdDispatch(p, cmd, {traceExtent.x, traceExtent.y, 1});
        });
    if (grid)
    {
        Froxel::Integrate(renderer, input.globalUBO, field);
        if (composite == FogComposite::Standalone)
            Froxel::Composite(renderer, input, outputs, field);
        else
        {
            outputs.fogGrid = field.params.grid;
            outputs.fogCells = field.cells;
            outputs.fogIntegral = field.integral;
        }
    }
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
