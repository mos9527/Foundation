#include "PathtracerDenoiser.hpp"
#include <Core/MemoryMapped.hpp>
#include <NRD.h>
#include <algorithm>
#include <cstring>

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

    bool HistoryChanged(RendererUBO const& a, RendererUBO const& b, RelaxCamera camera)
    {
        if (a.ptDenoiseHistoryEpoch != b.ptDenoiseHistoryEpoch || a.cameraProjection != b.cameraProjection ||
            a.cameraTanHalfFov != b.cameraTanHalfFov ||
            a.zNear != b.zNear || a.dbgMaterialFlags != b.dbgMaterialFlags || a.hasEnvMap != b.hasEnvMap ||
            a.envMapTextureIndex != b.envMapTextureIndex)
            return true;
        return camera == RelaxCamera::Pathtracer &&
            (a.ptMaxBounces != b.ptMaxBounces || a.ptFireflyClamp != b.ptFireflyClamp ||
             a.ptPrimaryLightVisibility != b.ptPrimaryLightVisibility || a.energyCompensation != b.energyCompensation);
    }

    ResourceHandle CreateTexture(Renderer* r, StringView name, RHIExtent2D extent, RHIResourceFormat format,
                                 RHITextureUsage extraUsage = {}, bool persistent = false)
    {
        const RHITextureDesc desc{
            .usage = extraUsage | RHITextureUsageBits::SampledImage | RHITextureUsageBits::StorageImage,
            .extent = {extent.x, extent.y, 1}, .format = format};
        return persistent ? r->CreatePersistentResource(name, desc) : r->CreateResource(name, desc);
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
            Vector<RHITextureView*> boundViews{GLOBAL_ALLOC};
        };
        struct Frame
        {
            RHIDeviceScopedHandle<RHIBuffer> constants;
            Vector<DispatchSets> dispatches{GLOBAL_ALLOC};
        };

        GPUScene const& scene;
        RendererUBO const* globals;
        RendererConfig config;
        RelaxCamera camera;
        RelaxGuides guides;
        RendererOutputs inputs;
        ResourceHandle diffuseOutput, specularOutput;
        nrd::Instance* instance{};
        nrd::InstanceDesc const* desc{};
        nrd::SPIRVBindingOffsets offsets{};
        Array<Texture, size_t(Resource::MAX_NUM)> external{};
        Vector<Texture> permanent, transient;
        RHIDeviceHandle<RHIDeviceDescriptorSetLayout> resourceLayout, constantLayout;
        RHIDeviceScopedHandle<RHIDeviceDescriptorPool> descriptorPool;
        Array<RHIDeviceScopedHandle<RHIDeviceSampler>, size_t(nrd::Sampler::MAX_NUM)> samplers{};
        Vector<RHIDeviceHandle<RHIPipelineState>> pipelines;
        Vector<Frame> frames;
        size_t constantStride{};
        RendererUBO previous{};
        uint64_t previousSceneHistoryKey{};
        float3 previousSun{};
        uint32_t historyLimit{};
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
            auto layout = [&](std::initializer_list<Tuple<uint32_t, uint32_t, RHIDescriptorType>> ranges)
            {
                Vector<Binding> bindings(r->GetAllocator());
                for (auto [base, count, type] : ranges)
                {
                    bindings.resize(std::max(bindings.size(), size_t(base + count)), Binding{.count = 0});
                    for (uint32_t i = 0; i < count; ++i)
                        bindings[base + i] = {.stage = RHIShaderStageBits::Compute, .type = type};
                }
                return r->GetPipelineCache().GetDescriptorSetLayout({.bindings = bindings});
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
                    {.resource = {.heap = RHIDeviceHeapType::Upload,
                                  .hostAccess = RHIResourceHostAccess::WriteOnly,
                                  .userData = Renderer::kBufferAllocationTag},
                     .usage = RHIBufferUsageBits::UniformBuffer,
                     .size = constantStride * limits.setsMaxNum});
            pipelines.resize(desc->pipelinesNum);
        }

        RHIPipelineState* GetPipeline(Renderer* r, uint16_t index)
        {
            if (!pipelines[index])
            {
                String asset(desc->pipelines[index].shaderIdentifier);
                std::replace(asset.begin(), asset.end(), '|', '.');
                auto path = r->GetApplication()->ResolveRelativePathBase(Format("Data/Shaders/NRD_{}.spv", asset));
                MemoryMappedFile shader(path, MemoryMappedAccess::ReadOnly);
                CHECK_MSG(shader.IsMapped() && shader.Size() % sizeof(uint32_t) == 0, "Invalid NRD shader {}", path);
                auto& cache = r->GetPipelineCache();
                RHIPipelineState::PipelineStateDesc::ShaderStage stage{
                    .desc = {.stage = RHIShaderStageBits::Compute, .entryPoint = desc->shaderEntryPoint},
                    .shaderModule = cache.GetShaderModule(AsBytes(shader.Bytes()), path.c_str())};
                RHIDeviceDescriptorSetLayout* layouts[]{resourceLayout.Get(), constantLayout.Get()};
                pipelines[index] = cache.GetPipelineState({.type = RHIDevicePipelineType::Compute,
                                                           .shaderStages = AsSpan(stage),
                                                           .descriptorSetLayouts = layouts},
                                                          desc->pipelines[index].shaderIdentifier);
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

            auto* pso = GetPipeline(r, dispatch.pipelineIndex);
            RHIDeviceDescriptorSet* bindings[]{sets.resources.Get(), sets.constants.Get()};
            cmd->DebugBegin(dispatch.name);
            cmd->SetPipeline({pso, RHIDevicePipelineType::Compute});
            cmd->BindDescriptorSet(RHIDevicePipelineType::Compute, pso, bindings);
            cmd->Dispatch(dispatch.gridWidth, dispatch.gridHeight, 1);
            cmd->DebugEnd();
        }

    public:
        RelaxPass(Allocator* allocator, GPUScene const& scene, RendererUBO const* globals, RendererConfig const& config, RelaxGuides guides,
                  RendererOutputs inputs, ResourceHandle diffuse, ResourceHandle specular, RelaxCamera camera) :
            scene(scene), globals(globals), config(config), camera(camera), guides(guides), inputs(inputs), diffuseOutput(diffuse),
            specularOutput(specular), permanent(allocator), transient(allocator), pipelines(allocator), frames(allocator)
        {
        }
        ~RelaxPass() override
        {
            if (instance)
                nrd::DestroyInstance(*instance);
        }

        void Setup(PassHandle pass, Renderer* r) override
        {
            const bool diffuse = inputs.diffuse != kInvalidHandle;
            const bool specular = inputs.specular != kInvalidHandle;
            const auto type = !diffuse ? nrd::Denoiser::RELAX_SPECULAR :
                              !specular ? nrd::Denoiser::RELAX_DIFFUSE : nrd::Denoiser::RELAX_DIFFUSE_SPECULAR;
            nrd::DenoiserDesc const denoiser{kRelax, type};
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
            if (diffuse)
            {
                external[size_t(Resource::IN_DIFF_RADIANCE_HITDIST)] = bind(inputs.diffuse, inputs.aovFormat);
                external[size_t(Resource::OUT_DIFF_RADIANCE_HITDIST)] = bind(diffuseOutput, inputs.aovFormat, true);
            }
            if (specular)
            {
                external[size_t(Resource::IN_SPEC_RADIANCE_HITDIST)] = bind(inputs.specular, inputs.aovFormat);
                external[size_t(Resource::OUT_SPEC_RADIANCE_HITDIST)] = bind(specularOutput, inputs.aovFormat, true);
            }
            external[size_t(Resource::IN_NORMAL_ROUGHNESS)] = bind(guides.normalRoughness, kRelaxNormalFormat);
            external[size_t(Resource::IN_MV)] = bind(inputs.motionVectors, RHIResourceFormat::R16G16SignedFloat);
            external[size_t(Resource::IN_VIEWZ)] = bind(guides.linearDepth, kRelaxDepthFormat);

            auto allocatePool = [&](auto& pool, Span<const nrd::TextureDesc> textures, char const* name,
                                    bool persistent)
            {
                for (auto const& texture : textures)
                {
                    uint32_t d = texture.downsampleFactor;
                    RHIExtent2D extent{(inputs.extent.x + d - 1) / d, (inputs.extent.y + d - 1) / d};
                    auto format = PoolFormat(texture.format);
                    auto handle = CreateTexture(r, Format("NRD {} {}", name, pool.size()), extent, format, {},
                                                persistent);
                    pool.push_back(bind(handle, format, true));
                }
            };
            allocatePool(permanent, {desc->permanentPool, desc->permanentPoolSize}, "History", true);
            allocatePool(transient, {desc->transientPool, desc->transientPoolSize}, "Scratch", false);
            CreateBindings(r);
            ConfigureHistory(UINT32_MAX);
        }

        void ConfigureHistory(uint32_t limit)
        {
            historyLimit = limit;
            nrd::RelaxSettings settings{};
            settings.minMaterialForDiffuse = 0.0f;
            settings.minMaterialForSpecular = 0.0f;
            if (camera == RelaxCamera::Pathtracer)
            {
                if (PTUsesCheckerboard(config.ptLightingSampling) && inputs.extent.x > 1u)
                    settings.checkerboardMode = nrd::CheckerboardMode::BLACK;
                settings.diffuseMaxAccumulatedFrameNum =
                    std::clamp(config.ptDenoiseDiffuseHistory, 1u, nrd::RELAX_MAX_HISTORY_FRAME_NUM);
                settings.specularMaxAccumulatedFrameNum =
                    std::clamp(config.ptDenoiseSpecularHistory, 1u, nrd::RELAX_MAX_HISTORY_FRAME_NUM);
            }
            else
            {
                settings.enableAntiFirefly = true;
                settings.atrousIterationNum = std::clamp(config.rasterRelaxIterations, 2u, 8u);
                settings.diffuseMaxAccumulatedFrameNum = std::min(settings.diffuseMaxAccumulatedFrameNum, limit);
                settings.specularMaxAccumulatedFrameNum = std::min(settings.specularMaxAccumulatedFrameNum, limit);
                settings.historyFixFrameNum = std::min(settings.historyFixFrameNum, limit - 1);
            }
            settings.diffuseMaxFastAccumulatedFrameNum =
                std::min(settings.diffuseMaxFastAccumulatedFrameNum, settings.diffuseMaxAccumulatedFrameNum);
            settings.specularMaxFastAccumulatedFrameNum =
                std::min(settings.specularMaxFastAccumulatedFrameNum, settings.specularMaxAccumulatedFrameNum);
            if (settings.checkerboardMode == nrd::CheckerboardMode::OFF)
                settings.hitDistanceReconstructionMode = nrd::HitDistanceReconstructionMode::AREA_3X3;
            CHECK(nrd::SetDenoiserSettings(*instance, kRelax, &settings) == nrd::Result::SUCCESS);
        }

        void Record(PassHandle, Renderer* r, RHICommandList* cmd) override
        {
            bool const raster = camera == RelaxCamera::Raster;
            if (!raster && initialized && config.ptRenderPaused && *config.ptRenderPaused)
                return;
            auto domain = raster ? GPUScene::HistoryDomain::RasterLighting : GPUScene::HistoryDomain::Surface;
            uint64_t const sceneHistoryKey = scene.GetReprojectionHistoryKey(domain);
            auto limit = raster ? scene.UpdateSunHistoryLimit(previousSun) : UINT32_MAX;
            bool reset = !initialized || !limit || !(raster ? config.rasterDenoiseTemporal : config.ptDenoiseTemporal) ||
                sceneHistoryKey != previousSceneHistoryKey || globals->frameNumber != previous.frameNumber + 1u ||
                HistoryChanged(*globals, previous, camera) ||
                (!raster && IsTraceDebugView(previous.dbgViewFlags, config.ptSharc));
            if (reset) limit = UINT32_MAX;
            if (limit != historyLimit) ConfigureHistory(limit);
            previousSceneHistoryKey = sceneHistoryKey;
            initialized = true;
            if (!raster && IsTraceDebugView(globals->dbgViewFlags, config.ptSharc))
            {
                previous = *globals;
                return;
            }

            nrd::CommonSettings settings{};
            float4x4 lightingGrid{1.0f};
            // Raster samples cover the entire viewport at arbitrary scales. Motion is already in UVs.
            const float2 step = raster ? float2(globals->fbWidth, globals->fbHeight) /
                float2(inputs.extent.x, inputs.extent.y) : float2(guides.pixelStep.x, guides.pixelStep.y);
            bool const reduced = guides.pixelStep.x > 1u || guides.pixelStep.y > 1u;
            if (reduced)
            {
                // A RELAX texel q represents render pixel q * step. Align both pixel centers
                // and account for the partial final row or column at odd render extents.
                const float2 gridSize = step * float2(inputs.extent.x, inputs.extent.y);
                const float2 scale = float2(globals->fbWidth, globals->fbHeight) / gridSize;
                const float2 offset = scale - 1.0f + (step - 1.0f) / gridSize;
                lightingGrid[0][0] = settings.motionVectorScale[0] = scale.x;
                lightingGrid[1][1] = settings.motionVectorScale[1] = scale.y;
                lightingGrid[3][0] = offset.x;
                lightingGrid[3][1] = -offset.y;
            }
            // Center ties on even integer grids are rounded down by half a render pixel.
            if (raster)
            {
                if (uint32_t(globals->fbWidth) % (2u * inputs.extent.x) == 0)
                    lightingGrid[3][0] = 1.0f / globals->fbWidth;
                if (uint32_t(globals->fbHeight) % (2u * inputs.extent.y) == 0)
                    lightingGrid[3][1] = -1.0f / globals->fbHeight;
            }
            auto setCamera = [&](RendererUBO const& ubo, float* projection, float* view, float* jitter)
            {
                float4x4 proj{0.0f};
                if (raster)
                {
                    float4x4 unjitter{1.0f};
                    unjitter[3][0] = -ubo.rasterJitterNDC.x;
                    unjitter[3][1] = -ubo.rasterJitterNDC.y;
                    proj = unjitter * ubo.proj;
                }
                else if (ubo.cameraProjection == to_integer(CameraProjection::Orthographic))
                    proj = ubo.proj;
                else
                {
                    // Match the pinhole projection in GeneratePrimaryRayDirection.
                    proj[0][0] = 1.0f / ubo.cameraTanHalfFov.x;
                    proj[1][1] = 1.0f / ubo.cameraTanHalfFov.y;
                    proj[2][3] = -1.0f;
                    proj[3][2] = ubo.zNear;
                }
                if (reduced || raster)
                    proj = lightingGrid * proj;
                if (raster || config.temporalReconstruction)
                {
                    // NRD wants the primary sample offset in top-left-origin denoiser pixels.
                    jitter[0] = -ubo.rasterJitterNDC.x * ubo.fbWidth * 0.5f / step.x;
                    jitter[1] = ubo.rasterJitterNDC.y * ubo.fbHeight * 0.5f / step.y;
                }
                std::memcpy(projection, &proj[0][0], sizeof(proj));
                std::memcpy(view, &ubo.view[0][0], sizeof(ubo.view));
            };
            setCamera(*globals, settings.viewToClipMatrix, settings.worldToViewMatrix, settings.cameraJitter);
            setCamera(reset ? *globals : previous, settings.viewToClipMatrixPrev, settings.worldToViewMatrixPrev,
                      settings.cameraJitterPrev);
            previous = *globals;
            for (int i = 0; i < 2; ++i)
            {
                uint16_t size = static_cast<uint16_t>(i ? inputs.extent.y : inputs.extent.x);
                settings.resourceSize[i] = settings.resourceSizePrev[i] = settings.rectSize[i] =
                    settings.rectSizePrev[i] = size;
            }
            if (globals->motionHistoryHeld)
            {
                // The texture holds the shutter exposure. The scene is stationary between renders,
                // so let NRD reproject the live inspection camera using zero world-space displacement.
                settings.isMotionVectorInWorldSpace = true;
                std::fill_n(settings.motionVectorScale, 3, 0.0f);
            }
            // The combined glass signal has no single reflected virtual position.
            // Reproject its history using the motion of the glass surface.
            if (!raster)
                settings.cameraAttachedReflectionMaterialID = kPTGlassMaterialID;
            settings.denoisingRange = kPTDenoisingRange;
            settings.frameIndex =
                !raster && PTUsesCheckerboard(config.ptLightingSampling) ? globals->frameNumber : sampleNumber++;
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

    void PreparePTLightingInputs(Renderer* r, RendererUBO const* globals, PTLightingSampling sampling,
                                 RendererOutputs& signals, RelaxGuides& guides)
    {
        const auto input = signals;
        const auto fullGuides = guides;
        const uint32_t sx = PTLightingStepX(sampling), sy = PTLightingStepY(sampling);
        const RHIExtent2D extent{(input.extent.x + sx - 1u) / sx, (input.extent.y + sy - 1u) / sy};
        const bool reduce = sy > 1u;
        signals.extent = extent;
        signals.diffuse = CreateTexture(r, "NRD Noisy Diffuse", extent, input.aovFormat);
        signals.specular = CreateTexture(r, "NRD Noisy Specular", extent, input.aovFormat);
        constexpr auto motionFormat = RHIResourceFormat::R16G16SignedFloat;
        if (reduce)
        {
            guides.pixelStep = {sx, sy};
            guides.normalRoughness = CreateTexture(r, "NRD Reduced Normal Roughness", extent, kRelaxNormalFormat);
            guides.linearDepth = CreateTexture(r, "NRD Reduced Depth", extent, kRelaxDepthFormat);
            signals.motionVectors = CreateTexture(r, "NRD Reduced Motion", extent, motionFormat);
        }
        r->CreatePass(
            "Prepare PT Lighting Samples", RHIDeviceQueueType::Graphics, 0,
            [=](PassHandle pass, Renderer* renderer)
            {
                auto shader =
                    reduce ? "Data/Shaders/ECSPTLightingInputs_Reduced.spv" : "Data/Shaders/ECSPTLightingInputs.spv";
                renderer->BindShader(pass, RHIShaderStageBits::Compute, "main",
                                     renderer->GetApplication()->ResolveRelativePathBase(shader),
                                     AsBytes(AsSpan(sampling)));
                renderer->BindPushConstant(pass, RHIShaderStageBits::Compute, 0, sizeof(globals->frameNumber));
                auto bind = [&](ResourceHandle src, const char* inName, ResourceHandle dst, const char* outName,
                                RHIResourceFormat format)
                {
                    RHITextureViewDesc view{.format = format, .range = RHITextureSubresourceRange::Create()};
                    renderer->BindTextureSRV(pass, src, inName, kCompute, view);
                    renderer->BindTextureUAV(pass, dst, outName, kCompute, view);
                };
                bind(input.diffuse, "inputDiffuse", signals.diffuse, "noisyDiffuse", input.aovFormat);
                bind(input.specular, "inputSpecular", signals.specular, "noisySpecular", input.aovFormat);
                if (reduce)
                {
                    bind(fullGuides.normalRoughness, "normalRoughness", guides.normalRoughness,
                         "reducedNormalRoughness", kRelaxNormalFormat);
                    bind(fullGuides.linearDepth, "linearDepth", guides.linearDepth, "reducedDepth", kRelaxDepthFormat);
                    bind(input.motionVectors, "motion", signals.motionVectors, "reducedMotion", motionFormat);
                }
            },
            [=](PassHandle pass, Renderer* renderer, RHICommandList* cmd)
            {
                renderer->CmdSetPipeline(pass, cmd);
                renderer->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, 0, globals->frameNumber);
                uint32_t width = !reduce && PTUsesCheckerboard(sampling) ? (extent.x + 1u) / 2u : extent.x;
                renderer->CmdDispatch(pass, cmd, {width, extent.y, 1u});
            });
    }
} // namespace

void BuildRelaxPass(Renderer* renderer, GPUScene const& scene, RendererUBO const* globals, RendererConfig const& cfg,
                    RelaxGuides const& guides, RendererOutputs& signals, RelaxCamera camera)
{
    auto const input = signals;
    CHECK(input.diffuse != kInvalidHandle || input.specular != kInvalidHandle);
    if (input.diffuse != kInvalidHandle)
        signals.diffuse = CreateTexture(renderer, "RELAX Diffuse", input.extent, input.aovFormat);
    if (input.specular != kInvalidHandle)
        signals.specular = CreateTexture(renderer, "RELAX Specular", input.extent, input.aovFormat);
    const char* name = input.diffuse == kInvalidHandle ? "NRD RELAX [Specular]" :
                       input.specular == kInvalidHandle ? "NRD RELAX [Diffuse]" : "NRD RELAX";
    renderer->CreatePassImpl<RelaxPass>(name, RHIDeviceQueueType::Graphics, 0, renderer->GetAllocator(), scene,
                                        globals, cfg, guides, input, signals.diffuse, signals.specular, camera);
}

void BuildPTDenoisePasses(Renderer* renderer, RendererResources const& gpu, RendererUBO const* globals,
                          RendererConfig const& cfg, PTDenoiserGuides const& guides, RendererOutputs& outputs)
{
    if (!cfg.ptDenoise)
        return;
    outputs.motionVectors = BuildGeometryMotionVectors(renderer, gpu, outputs);
    auto const input = outputs;
    auto filtered = input;
    auto filterGuides = guides.surface;
    if (cfg.ptLightingSampling != PTLightingSampling::Full)
        PreparePTLightingInputs(renderer, globals, cfg.ptLightingSampling, filtered, filterGuides);
    BuildRelaxPass(renderer, *gpu.scene, globals, cfg, filterGuides, filtered, RelaxCamera::Pathtracer);
    bool const reduce = PTLightingStepY(cfg.ptLightingSampling) > 1u;
    constexpr auto aovUsage = RHITextureUsageBits::TransferSource | RHITextureUsageBits::RenderTarget;
    outputs.diffuse = CreateTexture(renderer, "Denoised Diffuse", input.extent, input.aovFormat, aovUsage);
    outputs.specular = CreateTexture(renderer, "Denoised Specular", input.extent, input.aovFormat, aovUsage);
    renderer->CreatePass(
        "NRD Restore Material", RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle self, Renderer* r)
        {
            auto shader = reduce ? "Data/Shaders/ECSPTRemodulate_Reduced.spv" : "Data/Shaders/ECSPTRemodulate.spv";
            r->BindShader(self, RHIShaderStageBits::Compute, "main",
                          r->GetApplication()->ResolveRelativePathBase(shader),
                          reduce ? AsBytes(AsSpan(cfg.ptLightingSampling)) : Span<const char>{});
            RHITextureViewDesc view{.format = input.aovFormat, .range = RHITextureSubresourceRange::Create()};
            r->BindTextureSRV(self, input.diffuse, "inputDiffuse", kCompute, view);
            r->BindTextureSRV(self, input.specular, "inputSpecular", kCompute, view);
            r->BindTextureSRV(self, filtered.diffuse, "filteredDiffuse", kCompute, view);
            r->BindTextureSRV(self, filtered.specular, "filteredSpecular", kCompute, view);
            r->BindTextureSRV(self, guides.diffuseFactor, "diffuseFactor", kCompute, view);
            r->BindTextureSRV(self, guides.specularFactor, "specularFactor", kCompute, view);
            if (reduce)
            {
                r->BindTextureSRV(self, guides.surface.normalRoughness, "normalRoughness", kCompute,
                                  {.format = kRelaxNormalFormat, .range = view.range});
                r->BindTextureSRV(self, guides.surface.linearDepth, "linearDepth", kCompute,
                                  {.format = kRelaxDepthFormat, .range = view.range});
            }
            r->BindTextureUAV(self, outputs.diffuse, "outputDiffuse", kCompute, view);
            r->BindTextureUAV(self, outputs.specular, "outputSpecular", kCompute, view);
        },
        [=](PassHandle self, Renderer* r, RHICommandList* cmd)
        {
            r->CmdSetPipeline(self, cmd);
            r->CmdDispatch(self, cmd, {input.extent.x, input.extent.y, 1});
        });
}
