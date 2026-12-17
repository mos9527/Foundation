#include "FSR.hpp"
#include <Core/MemoryMapped.hpp>
#include <FidelityFX/host/ffx_fsr3upscaler.h>
#include <FidelityFX/gpu/fsr3upscaler/ffx_fsr3upscaler_resources.h>
#include <algorithm>
#include <bit>
#include <cmath>

namespace Postprocess
{
    namespace
    {
        constexpr auto compute = RHIPipelineStageBits::ComputeShader;
        constexpr auto transfer = RHIPipelineStageBits::Transfer;
        using Update = RHIDeviceDescriptorSet::UpdateDesc;
        using DescriptorSet = RHIDeviceDescriptorPoolScopedHandle<RHIDeviceDescriptorSet>;
        constexpr const char* shaders[] = {"prepare_inputs", "luma_pyramid",       "shading_change_pyramid",
                                           "shading_change", "prepare_reactivity", "luma_instability",
                                           "accumulate"};

        RHIResourceFormat FormatOf(FfxSurfaceFormat format)
        {
            using enum RHIResourceFormat;
            switch (format)
            {
            case FFX_SURFACE_FORMAT_R8_UNORM:
                return R8Unorm;
            case FFX_SURFACE_FORMAT_R8G8B8A8_UNORM:
                return R8G8B8A8Unorm;
            case FFX_SURFACE_FORMAT_R16_FLOAT:
                return R16SignedFloat;
            case FFX_SURFACE_FORMAT_R16G16_FLOAT:
                return R16G16SignedFloat;
            case FFX_SURFACE_FORMAT_R16G16B16A16_FLOAT:
                return R16G16B16A16SignedFloat;
            case FFX_SURFACE_FORMAT_R32_UINT:
                return R32Uint;
            case FFX_SURFACE_FORMAT_R32_FLOAT:
                return R32SignedFloat;
            case FFX_SURFACE_FORMAT_R32G32_FLOAT:
                return R32G32SignedFloat;
            case FFX_SURFACE_FORMAT_R32G32B32A32_FLOAT:
                return R32G32B32A32SignedFloat;
            default:
                CHECK_MSG(false, "Unsupported FSR texture format {}", int(format));
                return Undefined;
            }
        }

        // The SDK supplies resource descriptions, ping-pong selection, constants and jobs.
        // The graph owns the images. Descriptors and constant data are private to each in-flight frame.
        class UpscalePass final : public RenderPass
        {
            struct Texture
            {
                FfxResourceDescription desc{};
                ResourceHandle view{kInvalidHandle};
                Vector<ResourceHandle> mips{GLOBAL_ALLOC};
                RHITextureLayout layout{RHITextureLayout::General};
                RHIResourceAccess access{};
                bool initialClear{};
            };
            // FFX resource indices are fixed at context creation. The views at those
            // indices follow the SDK's read/write roles on each dispatch.
            struct HistoryPair
            {
                int slot1{}, slot2{};
            };
            struct Pipeline
            {
                RHIDeviceHandle<RHIPipelineState> state;
                RHIDeviceHandle<RHIDeviceDescriptorSetLayout> layout;
                Vector<uint32_t> samplerBindings{GLOBAL_ALLOC};
            };
            struct Frame
            {
                RHIDeviceScopedHandle<RHIBuffer> constants;
                Array<DescriptorSet, std::size(shaders)> sets;
            };
            Renderer* renderer{};
            PassHandle pass{};
            RendererUBO const* globals;
            GPUScene const* scene;
            float const* seconds;
            RHIExtent2D inputSize, outputSize;
            ResourceHandle color, depth, motion, output, reactive;
            bool packedReactive;
            alignas(std::max_align_t) FfxFsr3UpscalerContext context{};
            FfxFsr3UpscalerDispatchDescription dispatch{};
            Vector<Texture> textures; // FFX reserves zero for null resources.
            HistoryPair colorHistory, lumaHistory;
            Array<Pipeline, std::size(shaders)> pipelines;
            RHIDeviceScopedHandle<RHIDeviceDescriptorPool> pool;
            Vector<Frame> frames;
            Vector<RHIResourceAccess> jobAccesses;
            RHIDeviceScopedHandle<RHIDeviceSampler> samplers[2];
            RHICommandList* cmd{};
            uint8_t* constants{};
            size_t constantBytes{};
            uint64_t sceneKey{}, previousFrame{UINT64_MAX};
            uint32_t previousEpoch{};
            float2 previousFov{};
            float previousNear{};
            bool first{true};

            static UpscalePass& Self(FfxInterface* backend) { return *static_cast<UpscalePass*>(backend->device); }

            int BindTexture(ResourceHandle handle, FfxResourceDescription desc, RHIResourceFormat format, bool writable)
            {
                Texture t{.desc = desc, .mips = Vector<ResourceHandle>(renderer->GetAllocator())};
                auto aspect = format == RHIResourceFormat::D32SignedFloat ? RHITextureAspectFlagBits::Depth
                                                                          : RHITextureAspectFlagBits::Color;
                t.layout = writable ? RHITextureLayout::General : RHITextureLayout::ShaderReadOnly;
                auto bind = [&](uint32_t mip, uint32_t count)
                {
                    return renderer->BindTextureShaderView(
                        pass, handle, compute,
                        {.format = format, .range = RHITextureSubresourceRange::Create(aspect, mip, count)}, writable);
                };
                t.view = bind(0, desc.mipCount);
                for (uint32_t i = 0; i < desc.mipCount && writable; ++i)
                    t.mips.push_back(desc.mipCount == 1 ? t.view : bind(i, 1));
                textures.push_back(std::move(t));
                return int(textures.size() - 1);
            }

            int Allocate(FfxCreateResourceDescription const& resource, bool frameLocal = false)
            {
                // The FP32 reference Lanczos permutation evaluates the kernel analytically.
                if (resource.resourceDescription.format == FFX_SURFACE_FORMAT_R16_SNORM)
                    return 0;
                auto d = resource.resourceDescription;
                d.width = std::max(d.width, 1u);
                d.height = std::max(d.height, 1u);
                if (!d.mipCount)
                    d.mipCount = std::bit_width(std::max(d.width, d.height));
                // The SDK uses wide strings for its ASCII resource labels.
                String name;
                for (const wchar_t* c = resource.name; *c; ++c)
                    name.push_back(static_cast<char>(*c));
                auto format = FormatOf(d.format);
                RHITextureDesc desc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage |
                                                 RHITextureUsageBits::TransferDestination,
                                    .extent = {d.width, d.height, 1},
                                    .format = format,
                                    .mipLevels = d.mipCount};

                // Match the history indices in the FSR 3.1 upscaler host code.
                // https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v1.1.4/sdk/src/components/fsr3upscaler/ffx_fsr3upscaler.cpp#L867
                // On the first dispatch FSR reads slot 1 and writes slot 2 for both pairs.
                // Accumulation and Luma stay private because the SDK clears both sides at startup.
                auto history = [&](HistoryPair& pair, bool firstSlot)
                {
                    CHECK(resource.initData.type == FFX_RESOURCE_INIT_DATA_TYPE_UNINITIALIZED);
                    if (!pair.slot1)
                    {
                        auto handle = renderer->CreateTemporalResource(name, desc);
                        pair.slot1 = BindTexture(handle.Previous(), d, format, false);
                        pair.slot2 = BindTexture(handle.Current(), d, format, true);
                    }
                    return firstSlot ? pair.slot1 : pair.slot2;
                };
                switch (resource.id)
                {
                case FFX_FSR3UPSCALER_RESOURCE_IDENTIFIER_INTERNAL_UPSCALED_COLOR_1:
                    return history(colorHistory, true);
                case FFX_FSR3UPSCALER_RESOURCE_IDENTIFIER_INTERNAL_UPSCALED_COLOR_2:
                    return history(colorHistory, false);
                case FFX_FSR3UPSCALER_RESOURCE_IDENTIFIER_LUMA_HISTORY_1:
                    return history(lumaHistory, true);
                case FFX_FSR3UPSCALER_RESOURCE_IDENTIFIER_LUMA_HISTORY_2:
                    return history(lumaHistory, false);
                }

                // PrepareReactivity writes NewLocks sparsely. Accumulate reads it and zeros
                // every pixel for the next frame. Keep that zeroed image across the boundary.
                const bool locks = resource.id == FFX_FSR3UPSCALER_RESOURCE_IDENTIFIER_NEW_LOCKS;
                const bool scratch = !locks && resource.initData.type == FFX_RESOURCE_INIT_DATA_TYPE_UNINITIALIZED &&
                    (frameLocal || (d.flags & FFX_RESOURCE_FLAGS_ALIASABLE));
                auto h = scratch ? renderer->CreateResource(name, desc) : renderer->CreatePersistentResource(name, desc);
                int index = BindTexture(h, d, format, true);
                textures[index].initialClear = locks;
                // The default mask, exposure and SPD counter are all initialized to zero by the SDK.
                if (resource.initData.type != FFX_RESOURCE_INIT_DATA_TYPE_UNINITIALIZED)
                {
                    auto const& init = resource.initData;
                    bool zero = init.type == FFX_RESOURCE_INIT_DATA_TYPE_VALUE
                        ? init.value == 0
                        : std::all_of(static_cast<uint8_t*>(init.buffer),
                                      static_cast<uint8_t*>(init.buffer) + init.size, [](uint8_t v) { return v == 0; });
                    CHECK(zero);
                    textures[index].initialClear = true;
                }
                return index;
            }

            void CreatePipeline(FfxPass id, FfxPipelineDescription const& desc, FfxPipelineState& state)
            {
                // Sharpening, debug visualization and the automatic mask generator are optional SDK entry points.
                if (id >= pipelines.size())
                    return;
                auto& pipeline = pipelines[id];
                auto& cache = renderer->GetPipelineCache();
                auto path =
                    renderer->GetApplication()->ResolveRelativePathBase(Format("Data/Shaders/FSR_{}.spv", shaders[id]));
                MemoryMappedFile file(path, MemoryMappedAccess::ReadOnly);
                CHECK_MSG(file.IsMapped(), "Missing FSR shader {}", path);
                auto bytes = AsBytes(file.Bytes());
                using Binding = RHIDeviceDescriptorSetLayoutDesc::Binding;
                Vector<Binding> bindings(renderer->GetAllocator());
                for (auto const& b : cache.GetShaderReflection(bytes).mBindings)
                {
                    CHECK(b.count == 1 && b.descriptorSet == 0);
                    bindings.resize(std::max(bindings.size(), size_t(b.binding + 1)), Binding{.count = 0});
                    bindings[b.binding] = {.stage = RHIShaderStageBits::Compute, .type = b.type};
                    FfxResourceBinding* slot{};
                    switch (b.type)
                    {
                    case RHIDescriptorType::SampledImage:
                        slot = &state.srvTextureBindings[state.srvTextureCount++];
                        break;
                    case RHIDescriptorType::StorageImage:
                        slot = &state.uavTextureBindings[state.uavTextureCount++];
                        break;
                    case RHIDescriptorType::UniformBuffer:
                        slot = &state.constantBufferBindings[state.constCount++];
                        break;
                    case RHIDescriptorType::Sampler:
                        pipeline.samplerBindings.push_back(b.binding);
                        continue;
                    default:
                        CHECK(false);
                        continue;
                    }
                    slot->slotIndex = b.binding;
                    CHECK(b.name.size() < std::size(slot->name));
                    std::copy(b.name.begin(), b.name.end(), slot->name);
                }
                state.passId = id;
                std::copy_n(desc.name, std::size(state.name), state.name);
                pipeline.layout = cache.GetDescriptorSetLayout({.bindings = bindings});
                RHIPipelineState::PipelineStateDesc::ShaderStage stage{
                    .desc = {.stage = RHIShaderStageBits::Compute, .entryPoint = "CS"},
                    .shaderModule = cache.GetShaderModule(bytes, path.c_str())};
                // The prepare-reactivity shader reads raster G-buffer alpha or a standalone mask's red channel.
                const uint32_t maskChannel = packedReactive ? 3u : 0u;
                if (id == FFX_FSR3UPSCALER_PASS_PREPARE_REACTIVITY)
                    stage.desc.specializationData = AsBytes(AsSpan(maskChannel));
                RHIDeviceDescriptorSetLayout* layout = pipeline.layout.Get();
                pipeline.state = cache.GetPipelineState({.type = RHIDevicePipelineType::Compute,
                                                         .shaderStages = AsSpan(stage),
                                                         .descriptorSetLayouts = AsSpan(layout)},
                                                        shaders[id]);
            }

            // Declare write dependencies between the SDK jobs inside this graph pass, including transfer clears.
            void Barrier(Texture& t, RHIResourceAccess next)
            {
                if (t.layout != RHITextureLayout::General)
                    return;
                auto stage = [](RHIResourceAccess a) -> RHIPipelineStage
                { return (a & RHIResourceAccessBits::TransferWrite) ? transfer : compute; };
                if (t.access &&
                    (t.access != RHIResourceAccessBits::ShaderRead || next != RHIResourceAccessBits::ShaderRead))
                    cmd->SetImageTransition(renderer->DerefTextureView(t.view)->GetTexture(),
                                            {.srcAccess = t.access,
                                             .dstAccess = next,
                                             .srcStage = stage(t.access),
                                             .dstStage = stage(next),
                                             .srcImgLayout = t.layout,
                                             .dstImgLayout = t.layout,
                                             .srcImgRange = RHITextureSubresourceRange::Create(
                                                 RHITextureAspectFlagBits::Color, 0, t.desc.mipCount)});
                t.access = next;
            }

            void Clear(Texture& t, const float* values)
            {
                cmd->BeginTransition();
                Barrier(t, RHIResourceAccessBits::TransferWrite);
                cmd->EndTransition();
                cmd->ClearColorImage(
                    renderer->DerefTextureView(t.view)->GetTexture(), t.layout,
                    {values[0], values[1], values[2], values[3]},
                    RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color, 0, t.desc.mipCount));
            }

            void Compute(FfxComputeJobDescription const& job)
            {
                auto const& state = job.pipeline;
                auto& pipeline = pipelines.at(state.passId);
                auto& frame = frames[renderer->GetSync()];
                auto& set = frame.sets[state.passId];
                if (!set)
                {
                    set = pool->CreateDescriptorSet(pipeline.layout);
                    for (auto binding : pipeline.samplerBindings)
                    {
                        Update::Image image{.sampler = samplers[binding - 45].Get()};
                        set->Update({.binding = binding, .type = RHIDescriptorType::Sampler, .images = AsSpan(image)});
                    }
                }
                // Several SPD UAV mip bindings can refer to the same image.
                jobAccesses.assign(textures.size(), {});
                auto bind = [&](int id, uint32_t slot, bool write, uint32_t mip)
                {
                    auto& t = textures.at(id);
                    CHECK(t.view != kInvalidHandle);
                    jobAccesses[id] |= write ? RHIResourceAccessBits::ShaderRead | RHIResourceAccessBits::ShaderWrite
                                             : RHIResourceAccessBits::ShaderRead;
                    // AMD also binds unused mip slots at small render sizes.
                    auto view = write ? t.mips.at(mip < t.mips.size() ? mip : 0) : t.view;
                    Update::Image image{.imageView = renderer->DerefTextureView(view), .layout = t.layout};
                    set->Update({.binding = slot,
                                 .type = write ? RHIDescriptorType::StorageImage : RHIDescriptorType::SampledImage,
                                 .images = AsSpan(image)});
                };
                for (uint32_t i = 0; i < state.srvTextureCount; ++i)
                    bind(job.srvTextures[i].resource.internalIndex, state.srvTextureBindings[i].slotIndex, false, 0);
                for (uint32_t i = 0; i < state.uavTextureCount; ++i)
                    bind(job.uavTextures[i].resource.internalIndex, state.uavTextureBindings[i].slotIndex, true,
                         job.uavTextures[i].mip);
                for (uint32_t i = 0; i < state.constCount; ++i)
                {
                    auto const& cb = job.cbs[i];
                    Update::Buffer buffer{frame.constants.Get(),
                                          size_t(reinterpret_cast<uint8_t*>(cb.data) - constants),
                                          size_t(cb.num32BitEntries) * 4};
                    set->Update({.binding = state.constantBufferBindings[i].slotIndex,
                                 .type = RHIDescriptorType::UniformBuffer,
                                 .buffers = AsSpan(buffer)});
                }
                cmd->BeginTransition();
                for (size_t i = 1; i < textures.size(); ++i)
                    if (jobAccesses[i])
                        Barrier(textures[i], jobAccesses[i]);
                cmd->EndTransition();
                auto pso = pipeline.state.Get();
                auto descriptor = set.Get();
                cmd->DebugBegin(shaders[state.passId]);
                cmd->SetPipeline({pso, RHIDevicePipelineType::Compute});
                cmd->BindDescriptorSet(RHIDevicePipelineType::Compute, pso, AsSpan(descriptor));
                cmd->Dispatch(job.dimensions[0], job.dimensions[1], job.dimensions[2]);
                cmd->DebugEnd();
            }

            // Implement the FidelityFX SDK v1.1.4 backend callbacks for the frame graph.
            // https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v1.1.4/sdk/include/FidelityFX/host/ffx_interface.h
            FfxInterface Backend()
            {
                FfxInterface api{};
                api.device = this;
                api.fpGetSDKVersion = [](FfxInterface*) { return FfxVersionNumber(FFX_SDK_MAKE_VERSION(1, 1, 4)); };
                api.fpCreateBackendContext = [](FfxInterface*, FfxEffect, FfxEffectBindlessConfig*, uint32_t* id)
                {
                    *id = 0;
                    return FfxErrorCode(FFX_OK);
                };
                api.fpGetDeviceCapabilities = [](FfxInterface*, FfxDeviceCapabilities* caps)
                {
                    *caps = {};
                    caps->maximumSupportedShaderModel = FFX_SHADER_MODEL_6_0;
                    caps->waveLaneCountMin = caps->waveLaneCountMax = 32;
                    return FfxErrorCode(FFX_OK);
                };
                api.fpCreatePipeline = [](FfxInterface* api, FfxEffect, FfxPass id, uint32_t,
                                          const FfxPipelineDescription* desc, uint32_t, FfxPipelineState* state)
                {
                    Self(api).CreatePipeline(id, *desc, *state);
                    return FfxErrorCode(FFX_OK);
                };
                api.fpCreateResource =
                    [](FfxInterface* api, const FfxCreateResourceDescription* desc, uint32_t, FfxResourceInternal* out)
                {
                    out->internalIndex = Self(api).Allocate(*desc);
                    return FfxErrorCode(FFX_OK);
                };
                api.fpRegisterResource = [](FfxInterface*, const FfxResource* res, uint32_t, FfxResourceInternal* out)
                {
                    out->internalIndex = int(reinterpret_cast<uintptr_t>(res->resource));
                    return FfxErrorCode(FFX_OK);
                };
                api.fpGetResourceDescription = [](FfxInterface* api, FfxResourceInternal res)
                { return Self(api).textures.at(res.internalIndex).desc; };
                api.fpStageConstantBufferDataFunc =
                    [](FfxInterface* api, void* data, uint32_t size, FfxConstantBuffer* cb)
                {
                    auto& self = Self(api);
                    size_t offset = (self.constantBytes + 255u) & ~size_t(255);
                    CHECK(offset + size <= self.frames[self.renderer->GetSync()].constants->mDesc.size);
                    std::memcpy(self.constants + offset, data, size);
                    self.constantBytes = offset + size;
                    *cb = {size / 4, reinterpret_cast<uint32_t*>(self.constants + offset)};
                    return FfxErrorCode(FFX_OK);
                };
                // The SDK determines pass order before submitting jobs to this callback.
                // https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v1.1.4/sdk/src/components/fsr3upscaler/ffx_fsr3upscaler.cpp#L1142
                api.fpScheduleGpuJob = [](FfxInterface* api, const FfxGpuJobDescription* job)
                {
                    auto& self = Self(api);
                    switch (job->jobType)
                    {
                    case FFX_GPU_JOB_COMPUTE:
                        self.Compute(job->computeJobDescriptor);
                        break;
                    case FFX_GPU_JOB_CLEAR_FLOAT:
                        self.Clear(self.textures.at(job->clearJobDescriptor.target.internalIndex),
                                   job->clearJobDescriptor.color);
                        break;
                    case FFX_GPU_JOB_DISCARD:
                        break; // The graph handles aliasing at pass entry. Preserve the NewLocks clear.
                    default:
                        CHECK(false);
                    }
                    return FfxErrorCode(FFX_OK);
                };
                // Jobs are recorded immediately. Resources and pipelines live for the graph's lifetime.
                api.fpExecuteGpuJobs = [](FfxInterface*, FfxCommandList, uint32_t) { return FfxErrorCode(FFX_OK); };
                api.fpUnregisterResources = api.fpExecuteGpuJobs;
                api.fpDestroyResource = [](FfxInterface*, FfxResourceInternal, uint32_t)
                { return FfxErrorCode(FFX_OK); };
                api.fpDestroyPipeline = [](FfxInterface*, FfxPipelineState*, uint32_t) { return FfxErrorCode(FFX_OK); };
                api.fpDestroyBackendContext = [](FfxInterface*, uint32_t) { return FfxErrorCode(FFX_OK); };
                return api;
            }

        public:
            UpscalePass(Allocator* allocator, RendererUBO const* globals, GPUScene const* scene, float const* seconds,
                        RHIExtent2D inputSize, RHIExtent2D outputSize, ResourceHandle color, ResourceHandle depth,
                        ResourceHandle motion, ResourceHandle output, ResourceHandle reactive, bool packedReactive) :
                globals(globals), scene(scene), seconds(seconds), inputSize(inputSize), outputSize(outputSize),
                color(color), depth(depth), motion(motion), output(output), reactive(reactive),
                packedReactive(packedReactive), textures(1, allocator), frames(allocator), jobAccesses(allocator)
            {
            }
            ~UpscalePass() override { ffxFsr3UpscalerContextDestroy(&context); }

            void Setup(PassHandle handle, Renderer* r) override
            {
                renderer = r;
                pass = handle;
                FfxFsr3UpscalerContextDescription desc{};
                desc.flags = FFX_FSR3UPSCALER_ENABLE_HIGH_DYNAMIC_RANGE | FFX_FSR3UPSCALER_ENABLE_AUTO_EXPOSURE |
                    FFX_FSR3UPSCALER_ENABLE_DEPTH_INVERTED | FFX_FSR3UPSCALER_ENABLE_DEPTH_INFINITE;
                desc.maxRenderSize = {inputSize.x, inputSize.y};
                desc.maxUpscaleSize = {outputSize.x, outputSize.y};
                desc.backendInterface = Backend();
                CHECK(ffxFsr3UpscalerContextCreate(&context, &desc) == FFX_OK);
                auto external =
                    [&](ResourceHandle h, FfxSurfaceFormat ffx, RHIResourceFormat format, bool write, RHIExtent2D size)
                {
                    FfxResource res{};
                    res.description = {FFX_RESOURCE_TYPE_TEXTURE2D, ffx, size.x, size.y, 1, 1};
                    res.resource = reinterpret_cast<void*>(uintptr_t(BindTexture(h, res.description, format, write)));
                    return res;
                };
                dispatch.color = external(color, FFX_SURFACE_FORMAT_R16G16B16A16_FLOAT,
                                          RHIResourceFormat::R16G16B16A16SignedFloat, false, inputSize);
                dispatch.depth =
                    external(depth, FFX_SURFACE_FORMAT_R32_FLOAT, RHIResourceFormat::D32SignedFloat, false, inputSize);
                dispatch.motionVectors = external(motion, FFX_SURFACE_FORMAT_R16G16_FLOAT,
                                                  RHIResourceFormat::R16G16SignedFloat, false, inputSize);
                dispatch.output = external(output, FFX_SURFACE_FORMAT_R16G16B16A16_FLOAT,
                                           RHIResourceFormat::R16G16B16A16SignedFloat, true, outputSize);
                // The reactive mask controls how much history survives at rapidly changing pixels.
                // https://gpuopen.com/manuals/fidelityfx_sdk/techniques/super-resolution-upscaler/#reactive-mask
                if (reactive != kInvalidHandle)
                    dispatch.reactive = external(
                        reactive, packedReactive ? FFX_SURFACE_FORMAT_R10G10B10A2_UNORM : FFX_SURFACE_FORMAT_R8_UNORM,
                        packedReactive ? RHIResourceFormat::A2B10G10R10Unorm : RHIResourceFormat::R8Unorm, false,
                        inputSize);
                FfxFsr3UpscalerSharedResourceDescriptions shared{};
                CHECK(ffxFsr3UpscalerGetSharedResourceDescriptions(&context, &shared) == FFX_OK);
                // These shared images only connect jobs within this dispatch. PrepareInputs
                // writes depth and velocity, and FSR clears reconstructed depth every frame.
                auto scratch = [&](FfxCreateResourceDescription const& d)
                {
                    FfxResource res{};
                    res.description = d.resourceDescription;
                    res.resource = reinterpret_cast<void*>(uintptr_t(Allocate(d, true)));
                    return res;
                };
                dispatch.dilatedDepth = scratch(shared.dilatedDepth);
                dispatch.dilatedMotionVectors = scratch(shared.dilatedMotionVectors);
                dispatch.reconstructedPrevNearestDepth = scratch(shared.reconstructedPrevNearestDepth);
                dispatch.renderSize = desc.maxRenderSize;
                dispatch.upscaleSize = desc.maxUpscaleSize;
                dispatch.motionVectorScale = {float(inputSize.x), float(inputSize.y)};
                dispatch.viewSpaceToMetersFactor = dispatch.preExposure = 1.0f;

                auto* device = renderer->GetDevice();
                using S = RHIDeviceSampler::SamplerDesc;
                for (int i = 0; i < 2; ++i)
                {
                    auto filter = i ? S::Filter::Linear : S::Filter::NearestNeighbor;
                    samplers[i] =
                        device->CreateSampler({.addressMode = {S::AddressMode::ClampToEdge, S::AddressMode::ClampToEdge,
                                                               S::AddressMode::ClampToEdge},
                                               .filter = {filter, filter}});
                }
                uint32_t count = r->GetFrameSwaps() * uint32_t(pipelines.size());
                RHIDeviceDescriptorPool::PoolDesc::Binding sizes[] = {{RHIDescriptorType::SampledImage, count * 16},
                                                                      {RHIDescriptorType::StorageImage, count * 16},
                                                                      {RHIDescriptorType::UniformBuffer, count * 2},
                                                                      {RHIDescriptorType::Sampler, count * 2}};
                pool = device->CreateDescriptorPool({.bindings = sizes});
                frames.resize(r->GetFrameSwaps());
                for (auto& frame : frames)
                    frame.constants =
                        device->CreateBuffer({.resource = {.heap = RHIDeviceHeapType::Upload,
                                                           .hostAccess = RHIResourceHostAccess::WriteOnly,
                                                           .userData = Renderer::kBufferAllocationTag},
                                              .usage = RHIBufferUsageBits::UniformBuffer,
                                              .size = 768});
            }

            void Record(PassHandle, Renderer* r, RHICommandList* list) override
            {
                cmd = list;
                dispatch.commandList = list;
                auto& buffer = frames[r->GetSync()].constants;
                constants = buffer->Map<uint8_t>();
                constantBytes = 0;
                for (auto& t : textures)
                {
                    t.access = RHIResourceAccessBits::ShaderRead | RHIResourceAccessBits::ShaderWrite;
                    if (first && t.initialClear)
                    {
                        const float zero[4]{};
                        Clear(t, zero);
                    }
                }
                uint64_t key = scene->GetReprojectionHistoryKey();
                dispatch.reset = first || key != sceneKey || previousEpoch != globals->ptDenoiseHistoryEpoch ||
                    previousFrame + 1 != r->GetFrame() || previousFov != globals->cameraTanHalfFov ||
                    previousNear != globals->zNear;
                sceneKey = key;
                previousEpoch = globals->ptDenoiseHistoryEpoch;
                previousFrame = r->GetFrame();
                previousFov = globals->cameraTanHalfFov;
                previousNear = globals->zNear;
                // FSR samples current color at unjittered UV + jitter / renderSize (top-left origin).
                dispatch.jitterOffset = {globals->rasterJitterNDC.x * inputSize.x * .5f,
                                         -globals->rasterJitterNDC.y * inputSize.y * .5f};
                dispatch.frameTimeDelta = 1000.0f * *seconds;
                dispatch.cameraNear = FLT_MAX;
                dispatch.cameraFar = globals->zNear;
                dispatch.cameraFovAngleVertical = 2.0f * std::atan(globals->cameraTanHalfFov.y);
                CHECK(ffxFsr3UpscalerContextDispatch(&context, &dispatch) == FFX_OK);
                // FSR advances its slot index per dispatch, including resets. Exchange the SDK
                // bindings in lockstep so only the graph rotates the physical images.
                for (auto pair : {colorHistory, lumaHistory})
                    std::swap(textures[pair.slot1], textures[pair.slot2]);
                buffer->Flush(0, constantBytes);
                first = false;
            }
        };
    } // namespace

    float2 FSRJitter(uint64_t frame, uint32_t width, uint32_t outputWidth)
    {
        int phases = ffxFsr3UpscalerGetJitterPhaseCount(width, outputWidth);
        float2 offset{};
        ffxFsr3UpscalerGetJitterOffset(&offset.x, &offset.y, int(frame % phases), phases);
        return offset;
    }

    void BuildFSRUpscale(FeatureContext& ctx, RendererUBO const* globals, RHIExtent2D target, float const* seconds)
    {
        CHECK(globals && seconds && target.x >= ctx.outputs.extent.x && target.y >= ctx.outputs.extent.y);
        auto color = ctx.SceneColor();
        auto motion = ctx.MotionVectors();
        auto result = ctx.renderer->CreateResource("FSR reconstructed color",
                                                   RHITextureDesc{.usage = RHITextureUsageBits::SampledImage |
                                                                      RHITextureUsageBits::StorageImage |
                                                                      RHITextureUsageBits::TransferSource,
                                                                  .extent = {target.x, target.y, 1},
                                                                  .format = ctx.outputs.aovFormat});
        const bool packedReactive =
            ctx.outputs.reactiveMask == kInvalidHandle && ctx.outputs.normalMetallic != kInvalidHandle;
        const auto mask = packedReactive ? ctx.outputs.normalMetallic : ctx.outputs.reactiveMask;
        ctx.renderer->CreatePassImpl<UpscalePass>("FSR 3.1 Upscale", RHIDeviceQueueType::Graphics, 0,
                                                  ctx.renderer->GetAllocator(), globals, ctx.resources.scene, seconds,
                                                  ctx.outputs.extent, target, color, ctx.outputs.depth,
                                                  motion, result, mask, packedReactive);
        ctx.color = result;
        ctx.colorExtent = target;
    }
    Feature FSRFeature(FSRConfig const* config)
    {
        return {.config = config,
                .injectionPoint = InjectionPoint::Reconstruction,
                .callback = [](FeatureContext& ctx, const void* data)
                {
                    auto const& cfg = *static_cast<const FSRConfig*>(data);
                    BuildFSRUpscale(ctx, cfg.globals, cfg.outputExtent, cfg.frameSeconds);
                }};
    }
} // namespace Postprocess
