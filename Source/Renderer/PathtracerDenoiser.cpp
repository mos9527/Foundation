#include "PathtracerDenoiser.hpp"
#include <NRD.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <tuple>
#include <vector>

namespace
{
    constexpr nrd::Identifier kRelax = 1;
    constexpr auto kCompute = RHIPipelineStageBits::ComputeShader;
    using Resource = nrd::ResourceType;
    using DescriptorSet = RHIDeviceDescriptorPoolScopedHandle<RHIDeviceDescriptorSet>;
    using Update = RHIDeviceDescriptorSet::UpdateDesc;

    RHIResourceFormat PoolFormat(nrd::Format format)
    {
        switch (format)
        {
        case nrd::Format::R8_UNORM:
            return RHIResourceFormat::R8Unorm;
        case nrd::Format::RGBA8_UNORM:
            return RHIResourceFormat::R8G8B8A8Unorm;
        case nrd::Format::R16_SFLOAT:
            return RHIResourceFormat::R16SignedFloat;
        case nrd::Format::R32_SFLOAT:
            return RHIResourceFormat::R32SignedFloat;
        case nrd::Format::RGBA16_SFLOAT:
            return RHIResourceFormat::R16G16B16A16SignedFloat;
        default:
            CHECK_MSG(false, "Unsupported RELAX pool format {}", static_cast<int>(format));
        }
        return RHIResourceFormat::Undefined;
    }

    bool IsTraceDebugView(uint32_t flags, bool sharc)
    {
        constexpr auto materialViews =
            ViewFlagsBits::BaseColor | ViewFlagsBits::Normal | ViewFlagsBits::Position | ViewFlagsBits::TextureLOD;
        constexpr auto cacheViews =
            ViewFlagsBits::SHARCGrid | ViewFlagsBits::SHARCOccupancy | ViewFlagsBits::SHARCRadiance;
        return (flags & to_integer(materialViews)) || (sharc && (flags & to_integer(cacheViews)));
    }

    bool HistoryChanged(RendererUBO const& a, RendererUBO const& b)
    {
        return a.ptDenoiseHistoryEpoch != b.ptDenoiseHistoryEpoch || a.cameraProjection != b.cameraProjection ||
            a.aperture != b.aperture || a.cameraTanHalfFov != b.cameraTanHalfFov || a.zNear != b.zNear ||
            a.dbgMaterialFlags != b.dbgMaterialFlags || a.ptMaxBounces != b.ptMaxBounces ||
            a.ptFireflyClamp != b.ptFireflyClamp || a.ptPrimaryLightVisibility != b.ptPrimaryLightVisibility ||
            a.energyCompensation != b.energyCompensation || a.hasEnvMap != b.hasEnvMap ||
            a.envMapTextureIndex != b.envMapTextureIndex;
    }

    ResourceHandle CreateTexture(Renderer* r, StringView name, RHIExtent2D extent, RHIResourceFormat format,
                                 RHITextureUsage extraUsage = {})
    {
        return r->CreateResource(
            name,
            RHITextureDesc{.usage = extraUsage | RHITextureUsageBits::SampledImage | RHITextureUsageBits::StorageImage,
                           .extent = {extent.x, extent.y, 1},
                           .format = format});
    }

    // The SDK chooses its passes and ping-pong resources each frame. The graph owns the images and
    // synchronizes the pass boundaries. Barriers between the SDK's dispatches are recorded below.
    class RelaxPass final : public RenderPass
    {
        struct Texture
        {
            ResourceHandle view{kInvalidHandle};
            RHITextureLayout layout{};
            RHIResourceAccess lastAccess{};
        };
        struct DispatchSets
        {
            DescriptorSet resources;
            DescriptorSet constants;
            std::vector<RHITextureView*> boundViews;
        };
        struct Frame
        {
            RHIDeviceScopedHandle<RHIBuffer> constants;
            std::vector<DispatchSets> dispatches;
        };

        RendererUBO const* globals;
        RendererConfig config;
        PTDenoiserGuides guides;
        RendererOutputs inputs;
        ResourceHandle diffuseOutput, specularOutput;
        nrd::Instance* instance{};
        nrd::InstanceDesc const* desc{};
        nrd::SPIRVBindingOffsets offsets{};
        std::array<Texture, size_t(Resource::MAX_NUM)> external{};
        std::vector<Texture> permanent, transient;
        RHIDeviceScopedHandle<RHIDeviceDescriptorSetLayout> resourceLayout, constantLayout;
        RHIDeviceScopedHandle<RHIDeviceDescriptorPool> descriptorPool;
        std::array<RHIDeviceScopedHandle<RHIDeviceSampler>, size_t(nrd::Sampler::MAX_NUM)> samplers{};
        std::vector<RHIDeviceScopedHandle<RHIPipelineState>> pipelines;
        std::vector<Frame> frames;
        size_t constantStride{};
        RendererUBO previous{};
        uint32_t sampleNumber{};
        bool initialized{};

        Texture& GetTexture(nrd::ResourceDesc const& resource)
        {
            if (resource.type == Resource::PERMANENT_POOL)
                return permanent.at(resource.indexInPool);
            if (resource.type == Resource::TRANSIENT_POOL)
                return transient.at(resource.indexInPool);
            auto& texture = external.at(size_t(resource.type));
            CHECK_MSG(texture.view != kInvalidHandle, "Missing NRD resource {}",
                      nrd::GetResourceTypeString(resource.type));
            return texture;
        }

        void CreateBindings(Renderer* r)
        {
            auto* device = r->GetDevice();
            auto const& limits = desc->descriptorPoolDesc;
            using Binding = RHIDeviceDescriptorSetLayoutDesc::Binding;
            // Unused Vulkan binding numbers have descriptorCount = 0.
            auto layout = [&](std::initializer_list<std::tuple<uint32_t, uint32_t, RHIDescriptorType>> ranges)
            {
                std::vector<Binding> bindings;
                for (auto [base, count, type] : ranges)
                {
                    bindings.resize(std::max(bindings.size(), size_t(base + count)), Binding{.count = 0});
                    for (uint32_t i = 0; i < count; ++i)
                        bindings[base + i] = {.stage = RHIShaderStageBits::Compute, .type = type};
                }
                return device->CreateDescriptorSetLayout({.bindings = bindings});
            };
            CHECK(desc->resourcesSpaceIndex == 0 && desc->constantBufferAndSamplersSpaceIndex == 1);
            resourceLayout =
                layout({{offsets.textureOffset, limits.perSetTexturesMaxNum, RHIDescriptorType::SampledImage},
                        {offsets.storageTextureAndBufferOffset, limits.perSetStorageTexturesMaxNum,
                         RHIDescriptorType::StorageImage}});
            constantLayout = layout({{offsets.samplerOffset, desc->samplersNum, RHIDescriptorType::Sampler},
                                     {offsets.constantBufferOffset, 1, RHIDescriptorType::UniformBuffer}});
            uint32_t const count = limits.setsMaxNum * r->GetFrameSwaps();
            RHIDeviceDescriptorPool::PoolDesc::Binding const sizes[]{
                {RHIDescriptorType::SampledImage, count * limits.perSetTexturesMaxNum},
                {RHIDescriptorType::StorageImage, count * limits.perSetStorageTexturesMaxNum},
                {RHIDescriptorType::Sampler, count * desc->samplersNum},
                {RHIDescriptorType::UniformBuffer, count}};
            descriptorPool = device->CreateDescriptorPool({.bindings = sizes});
            using S = RHIDeviceSampler::SamplerDesc;
            for (uint32_t i = 0; i < desc->samplersNum; ++i)
            {
                auto filter =
                    desc->samplers[i] == nrd::Sampler::NEAREST_CLAMP ? S::Filter::NearestNeighbor : S::Filter::Linear;
                samplers[i] =
                    device->CreateSampler({.addressMode = {S::AddressMode::ClampToEdge, S::AddressMode::ClampToEdge,
                                                           S::AddressMode::ClampToEdge},
                                           .filter = {filter, filter}});
            }
            // Vulkan's required uniform-buffer offset alignment is at most 256 bytes.
            constantStride = (desc->constantBufferMaxDataSize + 255u) & ~255u;
            frames.resize(r->GetFrameSwaps());
            for (auto& frame : frames)
                frame.constants = device->CreateBuffer(
                    {.resource = {.heap = RHIDeviceHeapType::Upload, .hostAccess = RHIResourceHostAccess::WriteOnly},
                     .usage = RHIBufferUsageBits::UniformBuffer,
                     .size = constantStride * limits.setsMaxNum});
            pipelines.resize(desc->pipelinesNum);
        }

        RHIPipelineState* GetPipeline(RHIDevice* device, uint16_t index)
        {
            if (!pipelines[index])
            {
                auto const& shader = desc->pipelines[index].computeShaderSPIRV;
                CHECK(shader.bytecode && shader.size);
                auto module = device->CreateShaderModule(
                    {.source = {const_cast<char*>(static_cast<char const*>(shader.bytecode)), size_t(shader.size)}});
                RHIPipelineState::PipelineStateDesc::ShaderStage stage{
                    .desc = {.stage = RHIShaderStageBits::Compute, .entryPoint = desc->shaderEntryPoint},
                    .shaderModule = module.Get()};
                RHIDeviceDescriptorSetLayout* layouts[]{resourceLayout.Get(), constantLayout.Get()};
                pipelines[index] = device->CreatePipelineState({.type = RHIDevicePipelineType::Compute,
                                                                .shaderStages = AsSpan(stage),
                                                                .descriptorSetLayouts = layouts});
                pipelines[index]->DebugSetObjectName(desc->pipelines[index].shaderIdentifier);
            }
            return pipelines[index].Get();
        }

        void RecordDispatch(Renderer* r, RHICommandList* cmd, Frame& frame, uint32_t index,
                            nrd::DispatchDesc const& dispatch)
        {
            auto& sets = frame.dispatches[index];
            if (!sets.resources)
            {
                sets.resources = descriptorPool->CreateDescriptorSet(resourceLayout);
                sets.constants = descriptorPool->CreateDescriptorSet(constantLayout);
                Update::Buffer buffer{frame.constants.Get(), index * constantStride, desc->constantBufferMaxDataSize};
                sets.constants->Update({.binding = offsets.constantBufferOffset,
                                        .type = RHIDescriptorType::UniformBuffer,
                                        .buffers = AsSpan(buffer)});
                for (uint32_t i = 0; i < desc->samplersNum; ++i)
                {
                    Update::Image sampler{.sampler = samplers[i].Get()};
                    sets.constants->Update({.binding = offsets.samplerOffset + i,
                                            .type = RHIDescriptorType::Sampler,
                                            .images = AsSpan(sampler)});
                }
                auto const& limits = desc->descriptorPoolDesc;
                sets.boundViews.resize(
                    std::max(offsets.textureOffset + limits.perSetTexturesMaxNum,
                             offsets.storageTextureAndBufferOffset + limits.perSetStorageTexturesMaxNum));
            }

            uint32_t srv = offsets.textureOffset, uav = offsets.storageTextureAndBufferOffset;
            cmd->BeginTransition();
            for (uint32_t i = 0; i < dispatch.resourcesNum; ++i)
            {
                auto const& resource = dispatch.resources[i];
                auto& texture = GetTexture(resource);
                bool write = resource.descriptorType == nrd::DescriptorType::STORAGE_TEXTURE;
                auto binding = write ? uav++ : srv++;
                auto* view = r->DerefTextureView(texture.view);
                if (sets.boundViews[binding] != view)
                {
                    Update::Image image{.imageView = view, .layout = texture.layout};
                    sets.resources->Update(
                        {.binding = binding,
                         .type = write ? RHIDescriptorType::StorageImage : RHIDescriptorType::SampledImage,
                         .images = AsSpan(image)});
                    sets.boundViews[binding] = view;
                }
                RHIResourceAccess access =
                    write ? RHIResourceAccessBits::ShaderWrite : RHIResourceAccessBits::ShaderRead;
                if (texture.lastAccess && (write || (texture.lastAccess & RHIResourceAccessBits::ShaderWrite)))
                    cmd->SetImageTransition(view->GetTexture(),
                                            {.srcAccess = texture.lastAccess,
                                             .dstAccess = access,
                                             .srcStage = kCompute,
                                             .dstStage = kCompute,
                                             .srcImgLayout = texture.layout,
                                             .dstImgLayout = texture.layout,
                                             .srcImgRange = RHITextureSubresourceRange::Create()});
                texture.lastAccess = access;
            }
            cmd->EndTransition();

            auto* pso = GetPipeline(r->GetDevice(), dispatch.pipelineIndex);
            RHIDeviceDescriptorSet* bindings[]{sets.resources.Get(), sets.constants.Get()};
            cmd->DebugBegin(dispatch.name);
            cmd->SetPipeline({pso, RHIDevicePipelineType::Compute});
            cmd->BindDescriptorSet(RHIDevicePipelineType::Compute, pso, bindings);
            cmd->Dispatch(dispatch.gridWidth, dispatch.gridHeight, 1);
            cmd->DebugEnd();
        }

    public:
        RelaxPass(RendererUBO const* globals, RendererConfig const& config, PTDenoiserGuides guides,
                  RendererOutputs inputs, ResourceHandle diffuse, ResourceHandle specular) :
            globals(globals), config(config), guides(guides), inputs(inputs), diffuseOutput(diffuse),
            specularOutput(specular)
        {
        }
        ~RelaxPass() override
        {
            if (instance)
                nrd::DestroyInstance(*instance);
        }

        void Setup(PassHandle pass, Renderer* r) override
        {
            nrd::DenoiserDesc const denoiser{kRelax, nrd::Denoiser::RELAX_DIFFUSE_SPECULAR};
            CHECK(nrd::CreateInstance({.denoisers = &denoiser, .denoisersNum = 1}, instance) == nrd::Result::SUCCESS);
            desc = nrd::GetInstanceDesc(*instance);
            offsets = nrd::GetLibraryDesc()->spirvBindingOffsets;
            CHECK(inputs.extent.x <= UINT16_MAX && inputs.extent.y <= UINT16_MAX);

            auto bind = [&](ResourceHandle handle, RHIResourceFormat format, bool write = false) -> Texture
            {
                auto view = r->BindTextureShaderView(
                    pass, handle, kCompute, {.format = format, .range = RHITextureSubresourceRange::Create()}, write);
                return {view, write ? RHITextureLayout::General : RHITextureLayout::ShaderReadOnly};
            };
            external[size_t(Resource::IN_DIFF_RADIANCE_HITDIST)] = bind(inputs.diffuse, inputs.aovFormat);
            external[size_t(Resource::IN_SPEC_RADIANCE_HITDIST)] = bind(inputs.specular, inputs.aovFormat);
            external[size_t(Resource::IN_NORMAL_ROUGHNESS)] = bind(guides.normalRoughness, kPTDenoiserNormalFormat);
            // Static geometry has zero world-space motion. Reuse a finite texture with a zero
            // motionVectorScale. NRD derives camera motion from the two world-to-view matrices.
            external[size_t(Resource::IN_MV)] = external[size_t(Resource::IN_NORMAL_ROUGHNESS)];
            external[size_t(Resource::IN_VIEWZ)] = bind(guides.linearDepth, kPTDenoiserDepthFormat);
            external[size_t(Resource::OUT_DIFF_RADIANCE_HITDIST)] = bind(diffuseOutput, inputs.aovFormat, true);
            external[size_t(Resource::OUT_SPEC_RADIANCE_HITDIST)] = bind(specularOutput, inputs.aovFormat, true);

            auto allocatePool = [&](auto& pool, Span<const nrd::TextureDesc> textures, char const* name)
            {
                for (auto const& texture : textures)
                {
                    uint32_t d = texture.downsampleFactor;
                    RHIExtent2D extent{(inputs.extent.x + d - 1) / d, (inputs.extent.y + d - 1) / d};
                    auto format = PoolFormat(texture.format);
                    auto handle = CreateTexture(r, Format("NRD {} {}", name, pool.size()), extent, format);
                    pool.push_back(bind(handle, format, true));
                }
            };
            allocatePool(permanent, {desc->permanentPool, desc->permanentPoolSize}, "History");
            allocatePool(transient, {desc->transientPool, desc->transientPoolSize}, "Scratch");
            CreateBindings(r);
            nrd::RelaxSettings settings{};
            settings.minMaterialForDiffuse = 0.0f;
            settings.minMaterialForSpecular = 0.0f;
            settings.diffuseMaxAccumulatedFrameNum =
                std::clamp(config.ptDenoiseDiffuseHistory, 1u, nrd::RELAX_MAX_HISTORY_FRAME_NUM);
            settings.specularMaxAccumulatedFrameNum =
                std::clamp(config.ptDenoiseSpecularHistory, 1u, nrd::RELAX_MAX_HISTORY_FRAME_NUM);
            settings.diffuseMaxFastAccumulatedFrameNum =
                std::min(settings.diffuseMaxFastAccumulatedFrameNum, settings.diffuseMaxAccumulatedFrameNum);
            settings.specularMaxFastAccumulatedFrameNum =
                std::min(settings.specularMaxFastAccumulatedFrameNum, settings.specularMaxAccumulatedFrameNum);
            settings.hitDistanceReconstructionMode = nrd::HitDistanceReconstructionMode::AREA_3X3;
            CHECK(nrd::SetDenoiserSettings(*instance, kRelax, &settings) == nrd::Result::SUCCESS);
        }

        void Record(PassHandle, Renderer* r, RHICommandList* cmd) override
        {
            if (initialized && config.ptRenderPaused && *config.ptRenderPaused)
                return;
            bool reset = !initialized || !config.ptDenoiseTemporal || !guides.temporalSupported ||
                globals->aperture > 0.0f || HistoryChanged(*globals, previous) ||
                IsTraceDebugView(previous.dbgViewFlags, config.ptSharc);
            initialized = true;
            if (globals->cameraProjection != to_integer(CameraProjection::Perspective) ||
                IsTraceDebugView(globals->dbgViewFlags, config.ptSharc))
            {
                previous = *globals;
                return;
            }

            nrd::CommonSettings settings{};
            auto setCamera = [](RendererUBO const& ubo, float* projection, float* view)
            {
                // Match GeneratePrimaryRayDirection, independent of raster jitter.
                float4x4 proj{0.0f};
                proj[0][0] = 1.0f / ubo.cameraTanHalfFov.x;
                proj[1][1] = 1.0f / ubo.cameraTanHalfFov.y;
                proj[2][3] = -1.0f;
                proj[3][2] = ubo.zNear;
                std::memcpy(projection, &proj[0][0], sizeof(proj));
                std::memcpy(view, &ubo.view[0][0], sizeof(ubo.view));
            };
            setCamera(*globals, settings.viewToClipMatrix, settings.worldToViewMatrix);
            setCamera(reset ? *globals : previous, settings.viewToClipMatrixPrev, settings.worldToViewMatrixPrev);
            previous = *globals;
            for (int i = 0; i < 2; ++i)
            {
                uint16_t size = static_cast<uint16_t>(i ? inputs.extent.y : inputs.extent.x);
                settings.resourceSize[i] = settings.resourceSizePrev[i] = settings.rectSize[i] =
                    settings.rectSizePrev[i] = size;
            }
            settings.isMotionVectorInWorldSpace = true;
            std::fill_n(settings.motionVectorScale, 3, 0.0f);
            // The combined glass signal has no single reflected virtual position.
            // Reproject its history using the motion of the glass surface.
            settings.cameraAttachedReflectionMaterialID = kPTGlassMaterialID;
            settings.denoisingRange = kPTDenoisingRange;
            settings.frameIndex = sampleNumber++;
            settings.accumulationMode = reset ? nrd::AccumulationMode::RESTART : nrd::AccumulationMode::CONTINUE;
            CHECK(nrd::SetCommonSettings(*instance, settings) == nrd::Result::SUCCESS);
            nrd::DispatchDesc const* dispatches{};
            uint32_t count{};
            CHECK(nrd::GetComputeDispatches(*instance, &kRelax, 1, dispatches, count) == nrd::Result::SUCCESS);
            CHECK(count <= desc->descriptorPoolDesc.setsMaxNum);

            // The render graph synchronizes the previous frame's final access to each image.
            for (auto& texture : permanent)
                texture.lastAccess = {};
            for (auto& texture : transient)
                texture.lastAccess = {};
            for (auto& texture : external)
                texture.lastAccess = {};
            auto& frame = frames[r->GetSync()];
            if (frame.dispatches.size() < count)
                frame.dispatches.resize(count);
            auto* data = frame.constants->Map<uint8_t>();
            for (uint32_t i = 0; i < count; ++i)
            {
                auto const& dispatch = dispatches[i];
                CHECK(dispatch.constantBufferDataSize <= constantStride);
                if (dispatch.constantBufferDataSize)
                    std::memcpy(data + i * constantStride, dispatch.constantBufferData,
                                dispatch.constantBufferDataSize);
                RecordDispatch(r, cmd, frame, i, dispatch);
            }
            frame.constants->Flush(0, count * constantStride);
        }
    };
} // namespace

void BuildPTDenoisePasses(Renderer* renderer, RendererUBO const* globals, RendererConfig const& cfg,
                          PTDenoiserGuides const& guides, RendererOutputs& outputs)
{
    if (!cfg.ptDenoise)
        return;
    auto const input = outputs;
    auto filteredDiffuse = CreateTexture(renderer, "RELAX Diffuse", input.extent, input.aovFormat);
    auto filteredSpecular = CreateTexture(renderer, "RELAX Specular", input.extent, input.aovFormat);
    renderer->CreatePassImpl<RelaxPass>("NRD RELAX", RHIDeviceQueueType::Graphics, 0, globals, cfg, guides, input,
                                        filteredDiffuse, filteredSpecular);
    constexpr auto aovUsage = RHITextureUsageBits::TransferSource | RHITextureUsageBits::RenderTarget;
    outputs.diffuse = CreateTexture(renderer, "Denoised Diffuse", input.extent, input.aovFormat, aovUsage);
    outputs.specular = CreateTexture(renderer, "Denoised Specular", input.extent, input.aovFormat, aovUsage);
    renderer->CreatePass(
        "NRD Restore Material", RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle self, Renderer* r)
        {
            r->BindShader(self, RHIShaderStageBits::Compute, "main",
                          r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSPTRemodulate.spv"));
            RHITextureViewDesc view{.format = input.aovFormat, .range = RHITextureSubresourceRange::Create()};
            r->BindTextureSRV(self, input.diffuse, "inputDiffuse", kCompute, view);
            r->BindTextureSRV(self, input.specular, "inputSpecular", kCompute, view);
            r->BindTextureSRV(self, filteredDiffuse, "filteredDiffuse", kCompute, view);
            r->BindTextureSRV(self, filteredSpecular, "filteredSpecular", kCompute, view);
            r->BindTextureSRV(self, guides.diffuseFactor, "diffuseFactor", kCompute, view);
            r->BindTextureSRV(self, guides.specularFactor, "specularFactor", kCompute, view);
            r->BindTextureUAV(self, outputs.diffuse, "outputDiffuse", kCompute, view);
            r->BindTextureUAV(self, outputs.specular, "outputSpecular", kCompute, view);
        },
        [=](PassHandle self, Renderer* r, RHICommandList* cmd)
        {
            r->CmdSetPipeline(self, cmd);
            r->CmdDispatch(self, cmd, {input.extent.x, input.extent.y, 1});
        });
}
