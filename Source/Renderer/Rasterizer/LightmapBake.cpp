#include "LightmapBake.hpp"
#include "BakeScene.hpp"

namespace
{
    constexpr uint32_t kChunk = 4096, kSamples = 64, kDispatches = 8, kInFlight = 2;
    struct Batch
    {
        uint32_t first{}, count{}, total{}, bounces{}, seed{}, indirect{}, lightBVH{1}, sun{};
    };
    static_assert(sizeof(FLightmapSurface) == 40 && sizeof(Batch) == 32);
} // namespace

struct LightmapBake::State
{
    struct Submission
    {
        Array<RHIDeviceScopedHandle<RHIDeviceFence>, 2> fences;
        Array<RHIDeviceFence*, 2> handles{};
        uint32_t lastSample{};
    };
    GPUScene* source{};
    uint64_t key{};
    JobSystem* jobs{};
    JobBarrier setup;
    Array<RHIDeviceQueue*, 2> queues{};
    uint32_t queueCount{};
    Array<Submission, kInFlight> submissions{};
    uint32_t head{}, pending{};
    Span<RHIDeviceFence* const> Fences(Submission const& slot) const { return {slot.handles.data(), queueCount}; }

    UniquePtr<Renderer> graph;
    ResourceHandle mask, tasks, sums;
    Span<const FLightmapSurface> surfaces;
    Vector<FLightmapTexel> baked{GLOBAL_ALLOC};
    Batch batch;
    uint32_t groups{};
    size_t offset{};
    uint64_t completedPaths{};
};

LightmapBake::LightmapBake() = default;
LightmapBake::~LightmapBake() { Cancel(); }

bool LightmapBake::Begin(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs, GPUScene& scene,
                         Span<const FLightmapSurface> surfaces, FLightmap const& map, String& error)
{
    Cancel();
    error.clear();
    if (!device.Get()->GetCapabilities().raytracingInline || !scene.GetTLAS() || !scene.FixedTextureMipReady() ||
        !scene.GetLightCount() || !scene.GetInstanceCount())
    {
        error = "Lightmapping requires inline ray tracing and a committed scene with resident textures.";
        return false;
    }
    if (surfaces.empty() || !map.size || map.size > FLightmap::MaxSize || map.bindings.empty() || !map.samples ||
        map.samples > (1u << 20) || map.bounces > 16)
    {
        error = "Invalid lightmap settings or empty receiver layout.";
        return false;
    }
    const size_t pixels = size_t(map.size) * map.size;
    for (auto& s : surfaces)
        if (s.pixel >= pixels)
        {
            error = "Surface index outside lightmap.";
            return false;
        }
    state = ConstructUnique<State>(GLOBAL_ALLOC);
    auto& s = *state;
    s.source = &scene;
    s.key = scene.GetBakeSourceKey();
    s.surfaces = surfaces;
    s.baked.resize(pixels);
    s.batch = {0, 0, map.samples, map.bounces, 0, map.indirectOnly};
    s.jobs = jobs;
    s.queues = {device->GetDeviceQueue(RHIDeviceQueueType::Graphics),
                device->GetDeviceQueue(RHIDeviceQueueType::Compute)};
    s.queueCount = s.queues[0] == s.queues[1] ? 1u : 2u;
    for (auto& slot : s.submissions)
        for (uint32_t i = 0; i < s.queueCount; ++i)
        {
            slot.fences[i] = device->CreateFence();
            slot.handles[i] = slot.fences[i].Get();
        }
    RendererDesc desc{
        .asyncCompute = false, .threadCount = 0, .sharedPipelineCache = &cache, .headlessFramesInFlight = kInFlight};
    s.graph =
        ConstructUnique<Renderer>(GLOBAL_ALLOC, desc, device, RHIDeviceHandle<RHISwapchain>{}, jobs, GLOBAL_ALLOC);
    auto* r = s.graph.get();
    r->BeginSetup();
    auto gpu = CreateGPUSceneRendererResources(r, &scene);
    BuildGPUSceneUpdatePass(r, gpu);
    BuildGPUSceneAccelerationStructureUpdatePass(r, gpu);
    auto ubo = r->CreateResource(
        "Lightmap constants",
        RHIBufferDesc{.usage = RHIBufferUsageBits::UniformBuffer | RHIBufferUsageBits::TransferDestination,
                      .size = sizeof(RendererUBO)});
    r->CreatePass(
        "Update lightmap scene", RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle pass, Renderer* r) { r->BindBufferCopyDst(pass, ubo); },
        [=](PassHandle, Renderer* r, RHICommandList* cmd)
        {
            RendererUBO globals{};
            gpu.scene->UpdateUBO(globals);
            cmd->UpdateBuffer(r->DerefResource(ubo).Get<RHIBuffer*>(), 0, AsBytes(AsSpan(globals)));
        });
    BuildGPUSceneLightBVHRefitPasses(r, gpu, ubo);
    auto upload = [&](const char* name, size_t bytes)
    {
        return r->CreatePersistentResource(name,
                                           RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Upload,
                                                                      .hostAccess = RHIResourceHostAccess::WriteOnly,
                                                                      .coherent = true},
                                                         .usage = RHIBufferUsageBits::StorageBuffer,
                                                         .size = bytes});
    };
    auto mask = s.mask = upload("Lightmap contributors", scene.GetInstanceCount() * sizeof(uint32_t));
    auto tasks = s.tasks = upload("Lightmap surfaces", kChunk * sizeof(FLightmapSurface));
    auto sums = s.sums =
        r->CreatePersistentResource("Lightmap SH",
                                    RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Readback,
                                                               .hostAccess = RHIResourceHostAccess::ReadWrite,
                                                               .coherent = true},
                                                  .usage = RHIBufferUsageBits::StorageBuffer,
                                                  .size = kChunk * 4 * sizeof(float4)});
    auto sampler = r->CreateSampler(MakeTextureSamplerDesc(RendererConfig{}));
    using Address = RHIDeviceSampler::SamplerDesc::AddressMode;
    auto lut = r->CreateSampler({.addressMode = {Address::ClampToEdge, Address::ClampToEdge, Address::ClampToEdge}});
    r->CreatePass(
        "Trace lightmap", RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle pass, Renderer* r)
        {
            constexpr auto stage = RHIPipelineStageBits::ComputeShader;
            r->MakePassUncullable(pass);
            r->BindShader(pass, RHIShaderStageBits::Compute, "main",
                          r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSLightmap.spv"));
            BindBakeScene(r, pass, gpu, ubo);
            r->BindBufferStorageRead(pass, tasks, stage, "surfaces");
            r->BindBufferStorageRead(pass, mask, stage, "contributors");
            r->BindBufferUnordered(pass, sums, stage, "sums");
            r->BindDescriptorSetRead(pass, "gTextures2D", gpu.textures2D->GetDescriptorSetLayout());
            r->BindTextureSampler(pass, sampler, "gTexSampler");
            r->BindTextureSampler(pass, lut, "gLutSampler");
            r->BindPushConstant(pass, RHIShaderStageBits::Compute, 0, sizeof(Batch));
        },
        [=, &s](PassHandle pass, Renderer* r, RHICommandList* cmd)
        {
            r->CmdSetPipeline(pass, cmd);
            r->CmdBindDescriptorSet(pass, cmd, "gTextures2D", gpu.textures2D->GetDescriptorSet());
            constexpr auto stage = RHIPipelineStageBits::ComputeShader;
            constexpr auto rw = RHIResourceAccessBits::ShaderRead | RHIResourceAccessBits::ShaderWrite;
            auto params = s.batch;
            for (uint32_t i = 0; i < kDispatches && params.first < params.total; ++i)
            {
                if (params.first)
                {
                    cmd->BeginTransition();
                    cmd->SetBufferTransition(r->DerefResource(sums).Get<RHIBuffer*>(),
                                             {.srcAccess = rw, .dstAccess = rw, .srcStage = stage, .dstStage = stage});
                    cmd->EndTransition();
                }
                params.count = std::min(kSamples, params.total - params.first);
                r->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, 0, params);
                cmd->Dispatch(s.groups, 1, 1);
                params.first += params.count;
            }
        });
    s.setup = r->EndSetup(!jobs || !jobs->GetWorkerCount());
    return true;
}

bool LightmapBake::Advance(GPUScene& scene, String& error, bool wait)
{
    if (!state || state->source != &scene || state->key != scene.GetBakeSourceKey())
    {
        error = "Lightmap bake cancelled because the source scene changed.";
        Cancel();
        return false;
    }
    auto& s = *state;
    if (!s.setup.IsEmpty())
    {
        if (!wait)
            return true;
        s.jobs->Wait(s.setup);
    }
    auto* r = s.graph.get();
    auto* device = r->GetDevice();
    while (s.pending)
    {
        auto& slot = s.submissions[s.head];
        if (!device->WaitForFences(s.Fences(slot), true, wait ? SIZE_MAX : 0))
            break;
        s.completedPaths = uint64_t(s.offset) * s.batch.total + uint64_t(s.groups) * slot.lastSample;
        s.head = (s.head + 1) % kInFlight;
        --s.pending;
    }
    // All submissions for a chunk accumulate into the same SH buffer on the
    // graphics queue. Only read it or replace the task list after the last fence.
    if (!s.pending && s.batch.first == s.batch.total)
    {
        const auto* data = r->DerefResource(s.sums).Get<RHIBuffer*>()->Map<float4>();
        for (uint32_t i = 0; i < s.groups; ++i)
            if (!s.baked[s.surfaces[s.offset + i].pixel].Pack(data + 4 * i))
            {
                error = "Lightmap radiance is non-finite or exceeds the output format.";
                Cancel();
                return false;
            }
        s.offset += s.groups;
        s.groups = s.batch.first = 0;
    }
    if (Complete())
        return true;
    if (!s.groups)
    {
        if (!s.offset)
        {
            auto* enabled = r->DerefResource(s.mask).Get<RHIBuffer*>()->Map<uint32_t>();
            for (uint32_t i = 0; i < scene.GetInstanceCount(); ++i)
                enabled[i] = !(scene.GetInstance(i).type & to_integer(GSInstanceFlagsBits::Dynamic));
        }
        s.groups = uint32_t(std::min<size_t>(kChunk, s.surfaces.size() - s.offset));
        auto* list = r->DerefResource(s.tasks).Get<RHIBuffer*>()->Map<FLightmapSurface>();
        std::copy_n(s.surfaces.data() + s.offset, s.groups, list);
    }
    while (s.pending < kInFlight && s.batch.first < s.batch.total)
    {
        auto& slot = s.submissions[(s.head + s.pending) % kInFlight];
        r->BeginExecute();
        r->ExecuteFrame();
        device->ResetFences(s.Fences(slot));
        r->EndExecute({s.queues.data(), s.queueCount}, s.Fences(slot));
        s.batch.first = std::min(s.batch.total, s.batch.first + kDispatches * kSamples);
        slot.lastSample = s.batch.first;
        ++s.pending;
    }
    return true;
}

double LightmapBake::Progress() const
{
    if (!state || !state->setup.IsEmpty())
        return -1;
    return double(state->completedPaths) / (uint64_t(state->surfaces.size()) * state->batch.total);
}

bool LightmapBake::Complete() const { return state && state->offset == state->surfaces.size(); }

void LightmapBake::Finish(FLightmap& map)
{
    CHECK(Complete());
    map.texels = std::move(state->baked);
    Cancel();
}

void LightmapBake::Cancel()
{
    if (!state)
        return;
    auto& s = *state;
    if (!s.setup.IsEmpty())
        s.jobs->Wait(s.setup);
    for (uint32_t i = 0; i < s.pending; ++i)
    {
        auto& slot = s.submissions[(s.head + i) % kInFlight];
        const bool complete = s.graph->GetDevice()->WaitForFences(s.Fences(slot), true, SIZE_MAX);
        CHECK(complete);
    }
    s.graph->ReleaseAfterGPUCompletion();
    state.reset();
}

bool BakeLightmap(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs, GPUScene& scene,
                  Span<const FLightmapSurface> surfaces, FLightmap& map, String& error)
{
    LightmapBake bake;
    if (!bake.Begin(device, cache, jobs, scene, surfaces, map, error))
        return false;
    while (!bake.Complete())
        if (!bake.Advance(scene, error, true))
            return false;
    bake.Finish(map);
    return true;
}
