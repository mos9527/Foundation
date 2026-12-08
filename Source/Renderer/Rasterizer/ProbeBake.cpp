#include "ProbeBake.hpp"
#include <glm/gtc/packing.hpp>

namespace
{
    struct Batch
    {
        float3 lower;
        uint32_t firstProbe;
        float3 upper;
        uint32_t firstSample;
        uint3 counts;
        uint32_t batchSize, totalSamples, bounces, seed;
    };
    static_assert(sizeof(Batch) == 60);
} // namespace

bool ProbeBake::Begin(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs, GPUScene& scene,
                      ProbeBakeSettings const& input, String& error)
{
    Cancel();
    error.clear();
    uint32_t count = scene.GetInstanceCount();
    if (!device.Get()->GetCapabilities().raytracingInline || !scene.GetTLAS())
    {
        error = "Baking requires inline ray tracing and a scene acceleration structure.";
        return false;
    }
    if (!count || !scene.GetLightCount() || !input.grid.Size() || !input.samples || input.samples > (1u << 20) ||
        !input.batchSize || input.batchSize > 64 || input.bounces > 16 ||
        (!input.contributors.empty() && input.contributors.size() != count))
    {
        error = "Invalid probe grid, sample budget or scene contributors.";
        return false;
    }

    settings = input;
    settings.contributors = {};
    source = &scene;
    key = scene.GetBakeSourceKey();
    sums.assign(size_t(input.grid.Size()) * 9, float3(0));
    RendererDesc desc{.asyncCompute = false, .threadCount = 0, .sharedPipelineCache = &cache};
    graph = ConstructUnique<Renderer>(GLOBAL_ALLOC, desc, device, RHIDeviceHandle<RHISwapchain>{}, jobs, GLOBAL_ALLOC);
    auto* r = graph.get();
    r->BeginSetup();
    auto gpu = CreateGPUSceneRendererResources(r, &scene);
    BuildGPUSceneUpdatePass(r, gpu);
    BuildGPUSceneAccelerationStructureUpdatePass(r, gpu);
    auto ubo = r->CreateResource(
        "Probe scene constants",
        RHIBufferDesc{.usage = RHIBufferUsageBits::UniformBuffer | RHIBufferUsageBits::TransferDestination,
                      .size = sizeof(RendererUBO)});
    r->CreatePass(
        "Probe scene update", RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle pass, Renderer* r) { r->BindBufferCopyDst(pass, ubo); },
        [=](PassHandle, Renderer* r, RHICommandList* cmd)
        {
            RendererUBO globals{};
            gpu.scene->UpdateUBO(globals);
            cmd->UpdateBuffer(r->DerefResource(ubo).Get<RHIBuffer*>(), 0, AsBytes(AsSpan(globals)));
        });
    auto mask = r->CreateResource("Probe contributors",
                                  RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Upload,
                                                             .hostAccess = RHIResourceHostAccess::WriteOnly,
                                                             .coherent = true},
                                                .usage = RHIBufferUsageBits::StorageBuffer,
                                                .size = count * sizeof(uint32_t)});
    readback = r->CreateResource("Probe batch SH",
                                 RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Readback,
                                                            .hostAccess = RHIResourceHostAccess::ReadWrite,
                                                            .coherent = true},
                                               .usage = RHIBufferUsageBits::StorageBuffer,
                                               .size = std::min(chunk, input.grid.Size()) * 9 * sizeof(float3)});
    auto sampler = r->CreateSampler(MakeTextureSamplerDesc(RendererConfig{}));
    using Address = RHIDeviceSampler::SamplerDesc::AddressMode;
    auto lut = r->CreateSampler({.addressMode = {Address::ClampToEdge, Address::ClampToEdge, Address::ClampToEdge}});
    r->CreatePass(
        "Trace diffuse probes", RHIDeviceQueueType::Graphics, 0,
        [=, this](PassHandle pass, Renderer* r)
        {
            constexpr auto stage = RHIPipelineStageBits::ComputeShader;
            r->MakePassUncullable(pass);
            r->BindShader(pass, RHIShaderStageBits::Compute, "main",
                          r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSProbeTrace.spv"));
            r->BindBufferUniform(pass, ubo, stage, "globalParams");
            r->BindAccelerationStructureSRV(pass, gpu.tlas, stage, "TLAS");
            r->BindBufferStorageRead(pass, gpu.instanceBuffer, stage, "gInstances");
            r->BindBufferStorageRead(pass, gpu.materialBuffer, stage, "gMaterials");
            r->BindBufferStorageRead(pass, gpu.lightBuffer, stage, "gLights");
            r->BindBufferStorageRead(pass, gpu.emissiveClusterBuffer, stage, "gEmissiveClusters");
            r->BindBufferStorageRead(pass, gpu.primitiveBuffer, stage, "gPrimBuffer");
            r->BindBufferStorageRead(pass, gpu.dynamicPrimitiveBuffer, stage, "gDynamicPrimBuffer");
            r->BindBufferStorageRead(pass, mask, stage, "contributors");
            r->BindBufferUnordered(pass, readback, stage, "probeSums");
            r->BindDescriptorSetRead(pass, "gTextures2D", gpu.textures2D->GetDescriptorSetLayout());
            r->BindTextureSampler(pass, sampler, "gTexSampler");
            r->BindTextureSampler(pass, lut, "gLutSampler");
            r->BindPushConstant(pass, RHIShaderStageBits::Compute, 0, sizeof(Batch));
        },
        [this, gpu](PassHandle pass, Renderer* r, RHICommandList* cmd)
        {
            auto const& g = settings.grid;
            Batch pc{g.lower,   firstProbe,       g.upper,          firstSample,  g.counts,
                     batchSize, settings.samples, settings.bounces, settings.seed};
            r->CmdSetPipeline(pass, cmd);
            r->CmdBindDescriptorSet(pass, cmd, "gTextures2D", gpu.textures2D->GetDescriptorSet());
            r->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, 0, pc);
            cmd->Dispatch(groups, 1, 1);
        });
    r->EndSetup();
    auto* enabled = r->DerefResource(mask).Get<RHIBuffer*>()->Map<uint32_t>();
    for (uint32_t i = 0; i < count; ++i)
    {
        auto instance = scene.GetInstance(i);
        bool include = input.contributors.empty() ? !(instance.type & to_integer(GSInstanceFlagsBits::Dynamic))
                                                  : input.contributors[i] != 0;
        enabled[i] = include && (instance.type & kGSInstanceTypeMask) == kGSInstanceTypeMesh;
    }
    return true;
}

bool ProbeBake::Advance(GPUScene& scene, String& error)
{
    if (!Active() || source != &scene || key != scene.GetBakeSourceKey())
    {
        error = "Probe bake cancelled because the source scene changed.";
        Cancel();
        return false;
    }
    if (Complete())
        return true;
    batchSize = std::min(settings.batchSize, settings.samples - firstSample);
    groups = std::min(chunk, settings.grid.Size() - firstProbe);
    graph->BeginExecute();
    graph->ExecuteFrame();
    graph->EndExecute();
    graph->WaitForFrame();
    auto* data = graph->DerefResource(readback).Get<RHIBuffer*>()->Map<float3>();
    for (size_t i = 0; i < groups * 9; ++i)
        sums[firstProbe * 9 + i] += data[i];
    firstProbe += groups;
    if (firstProbe == settings.grid.Size())
    {
        firstProbe = 0;
        firstSample += batchSize;
    }
    return true;
}

float ProbeBake::Progress() const
{
    return Active() ? (float(firstSample) + float(firstProbe) * batchSize / settings.grid.Size()) / settings.samples
                    : 0;
}

bool ProbeBake::Finish(FProbeVolume& result, String& error)
{
    if (!Complete() || source->GetBakeSourceKey() != key)
    {
        error = "Probe bake is incomplete or out of date.";
        return false;
    }
    FProbeVolume asset;
    asset.grid = settings.grid;
    asset.probes.resize(asset.grid.Size());
    // Inverse uniform sphere PDF, then the L0/L1/L2 clamped cosine convolution divided by pi.
    for (size_t i = 0; i < sums.size(); ++i)
    {
        auto band = i % 9;
        float scale = 4 * pi<float>() / settings.samples * (band == 0 ? 1.f : band <= 3 ? 2.f / 3.f : .25f);
        for (int c = 0; c < 3; ++c)
            asset.probes[i / 9].rgb[3 * band + c] = glm::packHalf1x16(sums[i][c] * scale);
    }
    Cancel();
    if (!asset.Valid())
    {
        error = "Non-finite or overflowing probe lighting. Check the scene light intensities.";
        return false;
    }
    result = std::move(asset);
    return true;
}

void ProbeBake::Cancel()
{
    if (graph)
        graph->ReleaseAfterGPUCompletion();
    graph.reset();
    source = nullptr;
    sums = Vector<float3>(GLOBAL_ALLOC);
    firstSample = firstProbe = 0;
}

bool BakeProbeVolume(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs, GPUScene& scene,
                     ProbeBakeSettings const& settings, FProbeVolume& result, String& error)
{
    ProbeBake job;
    if (!job.Begin(device, cache, jobs, scene, settings, error))
        return false;
    while (!job.Complete())
        if (!job.Advance(scene, error))
            return false;
    return job.Finish(result, error);
}
