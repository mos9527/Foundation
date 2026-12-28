#include "LightmapBake.hpp"
#include "BakeScene.hpp"
#include <chrono>

namespace
{
    constexpr uint32_t kChunk = 8192, kSamples = 64, kDispatches = kBakeDispatches, kInFlight = 2;
    constexpr uint32_t kCacheSlots = 1u << 19, kMaxRefinement = LightmapBakeDebug::RefinementBlocks * kSamples;
    struct Batch
    {
        // Shared modes in IBakeSurfaceCache.h.
        enum Mode : uint32_t
        {
            Trace,
            Train = 2,
            Gather = 3,
            Refine = 6
        };
        uint32_t first{}, count{}, total{}, bounces{};
        Mode mode{};
        uint32_t indirect{}, lightBVH{1}, sun{};
        uint32_t cacheSlots{}, origins{}, offset{}, minimum{};
        float invCellSize{}, cacheRSE{}, gatherRSE{}, absoluteError{};
        uint32_t queueBase{sizeof(GatherCommands) / sizeof(uint32_t)}, queueStride{kChunk}, round{};
        uint32_t guideTasks{};
        float guideRadius{};
    };
    static_assert(sizeof(FLightmapSurface) == 40 && sizeof(Batch) == 84);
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
    ResourceHandle mask, tasks, sums, counts;
    Span<const FLightmapSurface> surfaces;
    Vector<FLightmapTexel> baked{GLOBAL_ALLOC};
    Batch batch;
    LightmapBakeStats stats;
    uint32_t groups{}, live{}, gatherLimit{}, completedSamples{};
    bool guided{}, feedback{};
    bool Gathering() const { return batch.mode == Batch::Gather || batch.mode == Batch::Trace; }
    // Before the first submission that can retire a texel all groups stay
    // live. The CPU can queue those full submissions without a checkpoint.
    bool Compact() const
    {
        return Gathering() && stats.adaptive && batch.first + kSamples * kDispatches >= batch.minimum;
    }
    uint32_t Capacity() const { return batch.mode == Batch::Refine ? batch.cacheSlots : uint32_t(surfaces.size()); }

    LightmapBakeDebug* debug{};
    using Clock = std::chrono::steady_clock;
    Clock::time_point lastPoll{};
    void Report()
    {
        if (!debug)
            return;
        auto& d = *debug;
        // Wall time includes polling and submission overhead. Start at the first
        // dispatch, exclude pipeline setup and stop before atlas resolution.
        auto now = Clock::now();
        double elapsed = std::chrono::duration<double>(now - lastPoll).count();
        lastPoll = now;
        if (d.phase == d.Train)
            d.trainSeconds += elapsed;
        else if (d.phase == d.Refine)
            d.refineSeconds += elapsed;
        else if (d.phase == d.Gather)
            d.gatherSeconds += elapsed;
        d.phase = batch.mode == Batch::Train ? d.Train
            : batch.mode == Batch::Refine    ? d.Refine
            : batch.offset == Capacity()     ? d.Finished
                                             : d.Gather;
        d.completed = batch.offset;
        d.total = Capacity();
        d.active = live;
        d.spp = completedSamples;
        d.stats = stats;
    }

    void NextChunk()
    {
        batch.offset += groups;
        groups = live = batch.first = completedSamples = 0;
        if (batch.offset < Capacity() || Gathering())
            return;
        batch.offset = 0;
        if (batch.mode == Batch::Train && batch.cacheRSE > 0)
        {
            batch.mode = Batch::Refine;
            batch.total = kMaxRefinement;
        }
        else
        {
            batch.mode = Batch::Gather;
            batch.total = gatherLimit;
        }
    }
};

LightmapBake::LightmapBake() = default;
LightmapBake::~LightmapBake() { Cancel(); }

bool LightmapBake::Begin(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs, GPUScene& scene,
                         Span<const FLightmapSurface> surfaces, FLightmap const& map, String& error,
                         LightmapBakeSettings settings, LightmapBakeDebug* debug)
{
    CheckBakeMeshLOD(scene);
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
    const bool cacheEnabled = settings.surfaceCache && map.bounces;
    if (surfaces.size() > pixels || !(settings.targetGatherRSE >= 0 && settings.targetGatherRSE <= 1) ||
        (settings.targetGatherRSE &&
         (!settings.minSamples || settings.minSamples > map.samples || !std::isfinite(settings.absoluteError) ||
          settings.absoluteError < 0)) ||
        (cacheEnabled &&
         (!settings.trainingSamples || settings.trainingSamples > (1u << 20) ||
          !(settings.targetCacheRSE >= 0 && settings.targetCacheRSE <= 1) || !std::isfinite(settings.cellSize) ||
          settings.cellSize < 0)))
    {
        error = "Invalid lightmap cache or adaptive sampling settings.";
        return false;
    }
    float3 lower = surfaces.front().position, upper = lower;
    for (auto& s : surfaces)
    {
        lower = min(lower, s.position);
        upper = max(upper, s.position);
        if (s.pixel >= pixels)
        {
            error = "Surface index outside lightmap.";
            return false;
        }
    }
    state = ConstructUnique<State>(GLOBAL_ALLOC);
    auto& s = *state;
    s.source = &scene;
    s.key = scene.GetBakeSourceKey();
    s.surfaces = surfaces;
    s.baked.resize(pixels);
    s.gatherLimit = map.samples;
    s.stats.adaptive = settings.targetGatherRSE > 0;
    auto& b = s.batch;
    b.bounces = map.bounces;
    b.indirect = map.indirectOnly;
    b.total = map.samples;
    b.minimum = settings.minSamples;
    b.gatherRSE = settings.targetGatherRSE;
    b.absoluteError = settings.absoluteError;
    const bool guided = settings.guidedGather && map.samples > kSamples;
    s.guided = guided;
    s.feedback = guided && settings.guideFeedback && map.samples > 256;
    b.guideRadius = length(upper - lower) / 64.f;
    if (cacheEnabled)
    {
        b.mode = Batch::Train;
        b.total = settings.trainingSamples;
        b.cacheSlots = kCacheSlots;
        b.cacheRSE = settings.targetCacheRSE;
        b.origins = b.cacheRSE > 0 ? 4u : 0u;
        float cell = settings.cellSize > 0 ? settings.cellSize : length(upper - lower) / 192.f;
        b.invCellSize = 1.f / std::max(cell, 1.e-6f);
    }
    if (debug)
    {
        s.debug = debug;
        *debug = {};
        debug->size = map.size;
        debug->coverage = uint32_t(surfaces.size());
        debug->limit = map.samples;
        debug->cacheTarget = b.cacheRSE;
        debug->gatherTarget = b.gatherRSE;
        debug->absoluteError = b.absoluteError;
        if (cacheEnabled || s.stats.adaptive)
            debug->texels.resize(pixels);
        for (auto& surface : surfaces)
            ++debug->At(surface.pixel).covered;
    }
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
                                                  .size = kChunk * 5 * sizeof(float4)});
    // Per task, 9 float4 accumulators and optionally 64 pilot bins + 72 CDF entries.
    // Feedback collects another 64 bins while neighbors read the last published snapshot.
    const uint32_t stride = 9 + (guided ? 16 + 18 : 0) + (s.feedback ? 16 : 0);
    auto accum = r->CreatePersistentResource(
        "Lightmap accumulation",
        RHIBufferDesc{.usage = RHIBufferUsageBits::StorageBuffer, .size = kChunk * stride * sizeof(float4)});
    // Tag, count, static RGB, squared norm and optional offset hit records.
    auto surfaceCache = CreateBakeSurfaceCache(r, b.cacheSlots, 6 + 4 * b.origins);
    const bool adaptive = s.stats.adaptive;
    auto gathering = [&s] { return s.Compact(); };
    auto queue = CreateBakeQueue(r, adaptive ? kChunk : 0u, gathering);
    auto sampler = r->CreateSampler(MakeTextureSamplerDesc(RendererConfig{}));
    using Address = RHIDeviceSampler::SamplerDesc::AddressMode;
    auto lut = r->CreateSampler({.addressMode = {Address::ClampToEdge, Address::ClampToEdge, Address::ClampToEdge}});
    const char* shader = s.feedback ? "Data/Shaders/ECSLightmap_Feedback.spv"
        : guided                    ? "Data/Shaders/ECSLightmap_Guided.spv"
                                    : "Data/Shaders/ECSLightmap.spv";
    r->CreatePass(
        "Trace lightmap", RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle pass, Renderer* r)
        {
            constexpr auto stage = RHIPipelineStageBits::ComputeShader;
            r->MakePassUncullable(pass);
            r->BindShader(pass, RHIShaderStageBits::Compute, "main",
                          r->GetApplication()->ResolveRelativePathBase(shader));
            BindBakeScene(r, pass, gpu, ubo);
            r->BindBufferStorageRead(pass, tasks, stage, "surfaces");
            r->BindBufferStorageRead(pass, mask, stage, "contributors");
            r->BindBufferUnordered(pass, sums, stage, "sums");
            r->BindBufferUnordered(pass, accum, stage, "accumulation");
            r->BindBufferUnordered(pass, surfaceCache, stage, "surfaceCache");
            r->BindBufferUnordered(pass, queue, stage, "gatherQueue");
            if (adaptive)
                r->BindBufferIndirectRead(pass, queue);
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
            auto* args = r->DerefResource(queue).Get<RHIBuffer*>();
            auto params = s.batch;
            params.guideTasks = s.groups; // Original task count, even after queue compaction.
            for (uint32_t i = 0; i < kDispatches && params.first < params.total; ++i)
            {
                if (i)
                {
                    cmd->BeginTransition();
                    cmd->SetBufferTransition(r->DerefResource(s.Gathering() ? accum : surfaceCache).Get<RHIBuffer*>(),
                                             {.srcAccess = rw, .dstAccess = rw, .srcStage = stage, .dstStage = stage});
                    if (s.Compact())
                    {
                        constexpr auto access = rw | RHIResourceAccessBits::IndirectCommandRead;
                        constexpr auto stages = stage | RHIPipelineStageBits::DrawIndirect;
                        cmd->SetBufferTransition(
                            args, {.srcAccess = access, .dstAccess = access, .srcStage = stages, .dstStage = stages});
                    }
                    cmd->EndTransition();
                }
                params.round = i;
                params.count = std::min(kSamples, params.total - params.first);
                r->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, 0, params);
                if (s.Compact() && i && params.first >= params.minimum)
                    cmd->DispatchIndirect(args, (i - 1) * sizeof(uint3));
                else
                    cmd->Dispatch(s.live, 1, 1);
                if (params.mode == Batch::Refine)
                    break; // One group owns each cell through all refinement rounds.
                params.first += params.count;
            }
        });
    if (adaptive)
        s.counts = ReadBakeCounts(r, queue, gathering);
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
        s.completedSamples = slot.lastSample;
        if (s.Gathering() && s.stats.adaptive && slot.lastSample >= s.batch.minimum)
        {
            // All non-final submissions have an even number of rounds.
            auto* counts = r->DerefResource(s.counts).Get<RHIBuffer*>()->Map<uint3>();
            s.live = counts[(slot.lastSample - 1) / kSamples % kDispatches].x;
        }
        s.head = (s.head + 1) % kInFlight;
        --s.pending;
    }
    auto& b = s.batch;
    if (!s.pending && s.groups && (!s.live || b.first == b.total))
    {
        const auto* data = r->DerefResource(s.sums).Get<RHIBuffer*>()->Map<float4>();
        if (b.mode == Batch::Train)
        {
            s.stats.trainingPaths += uint64_t(s.groups) * b.total;
            if (s.debug)
                for (auto& surface : s.surfaces.subspan(b.offset, s.groups))
                    ++s.debug->At(surface.pixel).trained;
        }
        else if (b.mode == Batch::Refine)
        {
            for (uint32_t i = 0; i < s.groups; ++i)
            {
                if (!data[i].y)
                    continue;
                uint32_t extra = uint32_t(data[i].x);
                ++s.stats.occupiedCells;
                s.stats.blackCells += !data[i].z;
                s.stats.cacheConverged += uint32_t(data[i].w);
                s.stats.refinementPaths += extra;
                s.stats.refinedCells += extra > 0;
                if (s.debug)
                    ++s.debug->extraBlocks[extra / kSamples];
            }
        }
        else
        {
            for (uint32_t i = 0; i < s.groups; ++i)
            {
                auto metrics = data[i * 5 + 4];
                s.stats.gatherPaths += uint32_t(metrics.x);
                if (s.guided)
                    s.stats.guidedPaths += uint32_t(metrics.x) - kSamples;
                if (s.feedback && metrics.x > 256)
                    s.stats.feedbackPaths += uint32_t(metrics.x) - 256;
                s.stats.reusedPaths += uint32_t(metrics.y);
                s.stats.converged += uint32_t(metrics.z);
                auto pixel = s.surfaces[b.offset + i].pixel;
                if (s.debug)
                {
                    auto& tile = s.debug->At(pixel);
                    ++tile.gathered;
                    tile.paths += uint32_t(metrics.x);
                    tile.reused += uint32_t(metrics.y);
                    tile.converged += uint32_t(metrics.z);
                    if (!s.debug->texels.empty())
                        s.debug->texels[pixel] = {uint32_t(metrics.x), uint32_t(1000.f * metrics.y / metrics.x + .5f),
                                                  uint32_t(metrics.z), metrics.w};
                }
                if (!s.baked[pixel].Pack(data + 5 * i))
                {
                    error = "Lightmap radiance is non-finite or exceeds the output format.";
                    Cancel();
                    return false;
                }
            }
        }
        s.NextChunk();
    }
    if (Complete())
    {
        s.Report();
        return true;
    }
    if (!s.groups)
    {
        if (!b.offset && b.mode != Batch::Refine)
        {
            auto* enabled = r->DerefResource(s.mask).Get<RHIBuffer*>()->Map<uint32_t>();
            for (uint32_t i = 0; i < scene.GetInstanceCount(); ++i)
                enabled[i] = scene.BakeContributor(i);
        }
        s.groups = s.live = std::min(kChunk, s.Capacity() - b.offset);
        if (b.mode != Batch::Refine)
        {
            auto* list = r->DerefResource(s.tasks).Get<RHIBuffer*>()->Map<FLightmapSurface>();
            std::copy_n(s.surfaces.data() + b.offset, s.groups, list);
        }
    }
    s.Report();
    // A compacted submission needs the survivor count for its next dispatch.
    while (s.pending < (s.Compact() ? 1u : kInFlight) && b.first < b.total)
    {
        auto& slot = s.submissions[(s.head + s.pending) % kInFlight];
        r->BeginExecute();
        r->ExecuteFrame();
        device->ResetFences(s.Fences(slot));
        r->EndExecute({s.queues.data(), s.queueCount}, s.Fences(slot));
        b.first = b.mode == Batch::Refine ? b.total : std::min(b.total, b.first + kDispatches * kSamples);
        slot.lastSample = b.first;
        ++s.pending;
    }
    return true;
}

double LightmapBake::Progress() const
{
    if (!state || !state->setup.IsEmpty())
        return -1;
    auto& s = *state;
    double done = s.batch.offset + (s.groups - s.live) + s.live * double(s.completedSamples) / s.batch.total;
    double fraction = done / s.Capacity();
    // Training costs depend on cell variance and the gather budget is only a cap.
    double train = s.batch.cacheSlots ? .10 : 0;
    double refine = s.batch.cacheRSE > 0 ? .10 : 0;
    if (s.batch.mode == Batch::Train)
        return train * fraction;
    if (s.batch.mode == Batch::Refine)
        return train + refine * fraction;
    return train + refine + (1 - train - refine) * fraction;
}

const char* LightmapBake::Stage() const
{
    if (!state || !state->setup.IsEmpty())
        return "Preparing pipeline";
    if (state->batch.mode == Batch::Train)
        return "Training surface cache";
    if (state->batch.mode == Batch::Refine)
        return "Refining surface cache";
    if (state->guided)
        return state->stats.adaptive ? "Adaptive guided gather" : "Guided gather";
    return state->stats.adaptive ? "Adaptive gather" : "Gathering";
}

bool LightmapBake::Complete() const
{
    return state && state->Gathering() && state->batch.offset == state->surfaces.size();
}

LightmapBakeStats LightmapBake::Finish(FLightmap& map)
{
    CHECK(Complete());
    map.texels = std::move(state->baked);
    auto stats = state->stats;
    Cancel();
    return stats;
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
                  Span<const FLightmapSurface> surfaces, FLightmap& map, String& error, LightmapBakeSettings settings,
                  LightmapBakeStats* stats)
{
    LightmapBake bake;
    if (!bake.Begin(device, cache, jobs, scene, surfaces, map, error, settings))
        return false;
    while (!bake.Complete())
        if (!bake.Advance(scene, error, true))
            return false;
    auto result = bake.Finish(map);
    if (stats)
        *stats = result;
    return true;
}
