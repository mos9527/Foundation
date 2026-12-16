#include "LightmapBake.hpp"
#include "BakeScene.hpp"

bool BakeLightmap(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs, GPUScene& scene,
                  Span<const FLightmapSurface> surfaces, FLightmap& map, String& error)
{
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
    struct Batch
    {
        uint32_t first{}, count{}, total{}, bounces{}, seed{}, indirect{}, lightBVH{1}, sun{};
    };
    static_assert(sizeof(FLightmapSurface) == 40 && sizeof(Batch) == 32);
    Batch batch{0, 0, map.samples, map.bounces, 0, map.indirectOnly};
    constexpr uint32_t chunk = 4096;
    uint32_t groups = 0;
    RendererDesc desc{
        .asyncCompute = false, .threadCount = 0, .sharedPipelineCache = &cache, .headlessFramesInFlight = 1};
    auto graph =
        ConstructUnique<Renderer>(GLOBAL_ALLOC, desc, device, RHIDeviceHandle<RHISwapchain>{}, jobs, GLOBAL_ALLOC);
    auto* r = graph.get();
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
    auto mask = upload("Lightmap contributors", scene.GetInstanceCount() * sizeof(uint32_t));
    auto tasks = upload("Lightmap surfaces", chunk * sizeof(FLightmapSurface));
    auto sums = r->CreatePersistentResource("Lightmap SH",
                                            RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Readback,
                                                                       .hostAccess = RHIResourceHostAccess::ReadWrite,
                                                                       .coherent = true},
                                                          .usage = RHIBufferUsageBits::StorageBuffer,
                                                          .size = chunk * 4 * sizeof(float4)});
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
        [=, &batch, &groups](PassHandle pass, Renderer* r, RHICommandList* cmd)
        {
            r->CmdSetPipeline(pass, cmd);
            r->CmdBindDescriptorSet(pass, cmd, "gTextures2D", gpu.textures2D->GetDescriptorSet());
            constexpr auto stage = RHIPipelineStageBits::ComputeShader;
            constexpr auto rw = RHIResourceAccessBits::ShaderRead | RHIResourceAccessBits::ShaderWrite;
            auto params = batch;
            for (uint32_t i = 0; i < 8 && params.first < params.total; ++i)
            {
                if (i)
                {
                    cmd->BeginTransition();
                    cmd->SetBufferTransition(r->DerefResource(sums).Get<RHIBuffer*>(),
                                             {.srcAccess = rw, .dstAccess = rw, .srcStage = stage, .dstStage = stage});
                    cmd->EndTransition();
                }
                params.count = std::min(64u, params.total - params.first);
                r->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, 0, params);
                cmd->Dispatch(groups, 1, 1);
                params.first += params.count;
            }
        });
    r->EndSetup();
    auto* enabled = r->DerefResource(mask).Get<RHIBuffer*>()->Map<uint32_t>();
    for (uint32_t i = 0; i < scene.GetInstanceCount(); ++i)
        enabled[i] = !(scene.GetInstance(i).type & to_integer(GSInstanceFlagsBits::Dynamic));
    auto* list = r->DerefResource(tasks).Get<RHIBuffer*>()->Map<FLightmapSurface>();
    Vector<FLightmapTexel> baked(pixels, GLOBAL_ALLOC);
    for (size_t offset = 0; offset < surfaces.size(); offset += groups)
    {
        groups = uint32_t(std::min<size_t>(chunk, surfaces.size() - offset));
        std::copy_n(surfaces.data() + offset, groups, list);
        for (batch.first = 0; batch.first < batch.total; batch.first += 8 * 64)
        {
            r->BeginExecute();
            r->ExecuteFrame();
            r->EndExecute();
            r->WaitForFrame();
        }
        const auto* data = r->DerefResource(sums).Get<RHIBuffer*>()->Map<float4>();
        for (uint32_t i = 0; i < groups; ++i)
            if (!baked[surfaces[offset + i].pixel].Pack(data + 4 * i))
            {
                error = "Lightmap radiance is non-finite or exceeds the output format.";
                return false;
            }
    }
    r->ReleaseAfterGPUCompletion();
    map.texels = std::move(baked);
    return true;
}
