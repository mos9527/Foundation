#include "MaterialBins.hpp"
#include "../GPUScene.hpp"

namespace
{
    constexpr auto kCompute = RHIPipelineStageBits::ComputeShader;
    constexpr auto kCS = RHIShaderStageBits::Compute;
    constexpr auto kQueue = RHIDeviceQueueType::Graphics;
    constexpr auto kID = RHIResourceFormat::R32Uint;
    constexpr auto kColor = RHIResourceFormat::R8G8B8A8Unorm;
    constexpr size_t kCommandSize = 3 * sizeof(uint32_t);
    static_assert(sizeof(MaterialTile) == 12 && kMaterialTileSize * kMaterialTileSize == 64);
    static_assert(kRasterProgramCount <= 32); // Each lane initializes one 32-bit mask word.

    RHITextureViewDesc View(RHIResourceFormat format)
    {
        return {.format = format, .range = RHITextureSubresourceRange::Create()};
    }
} // namespace

void BuildMaterialPasses(Renderer* renderer, RendererResources const& gpu, RasterMaterialPass pass,
                         RasterMaterialCapture* capture)
{
    auto visibility = [=](PassHandle p, Renderer* r)
    {
        r->BindTextureSRV(p, pass.visibility, "visibility", kCompute, View(kID));
        r->BindBufferUniform(p, pass.globals, kCompute, "globalParams");
        r->BindBufferStorageRead(p, pass.tasks, kCompute, "inTasks");
        r->BindBufferStorageRead(p, gpu.instanceBuffer, kCompute, "instances");
    };
    auto geometry = [=](PassHandle p, Renderer* r)
    {
        r->BindBufferStorageRead(p, gpu.primitiveBuffer, kCompute, "primitive");
        r->BindBufferStorageRead(p, gpu.dynamicPrimitiveBuffer, kCompute, "dynamicPrimitives");
    };
    auto fullscreen = [=](PassHandle p, Renderer* r, RHICommandList* cmd)
    {
        r->CmdSetPipeline(p, cmd);
        r->CmdDispatch(p, cmd, {pass.extent.x, pass.extent.y, 1});
    };
    if (pass.counts == kInvalidHandle)
    {
        if (capture)
            *capture = {.visibility = pass.visibility};
        renderer->CreatePass(
            "Visibility debug", kQueue, 0u,
            [=](PassHandle p, Renderer* r)
            {
                r->BindShader(p, kCS, "main",
                              r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSVisibilityDebug.spv"));
                visibility(p, r);
                geometry(p, r);
                r->BindTextureUAV(p, pass.instanceID, "instanceID", kCompute, View(kID));
                r->BindTextureUAV(p, pass.base, "debugOutput", kCompute, View(kColor));
            },
            std::move(fullscreen));
        return;
    }

    // Bound storage by construction. Each (program, tile) can append at most once, even if all
    // 64 pixels have different materials. Round up the last partial tile along both axes.
    auto grid = (pass.extent + (kMaterialTileSize - 1u)) / kMaterialTileSize;
    size_t capacity = size_t(grid.x) * grid.y;
    CHECK(grid.x <= 65535 && grid.y <= 65535 && capacity <= kMaterialDispatchWidth * 65535u);
    using enum RHIBufferUsageBits;
    auto tiles = renderer->CreateResource("Material tiles",
                                          RHIBufferDesc{.usage = StorageBuffer | TransferSource,
                                                        .size = kRasterProgramCount * capacity * sizeof(MaterialTile)});
    auto commands = renderer->CreateResource("Material dispatch arguments",
                                             RHIBufferDesc{.usage = StorageBuffer | IndirectBuffer | TransferSource,
                                                           .size = kRasterProgramCount * kCommandSize});
    bool check = pass.debug || capture;
    auto writes = check ? renderer->CreateResource("Material writes",
                                                   RHITextureDesc{.usage = RHITextureUsageBits::StorageImage |
                                                                      RHITextureUsageBits::SampledImage |
                                                                      RHITextureUsageBits::TransferSource,
                                                                  .extent = {pass.extent.x, pass.extent.y, 1},
                                                                  .format = kID})
                        : kInvalidHandle;
    if (capture)
        *capture = {pass.counts, commands, tiles, writes, pass.visibility};
    auto outputs = [=](PassHandle p, Renderer* r)
    {
        r->BindTextureUAV(p, pass.instanceID, "instanceID", kCompute, View(kID));
        r->BindTextureUAV(p, pass.base, "baseColorRoughness", kCompute, View(kColor));
        r->BindTextureUAV(p, pass.normal, "normalMetallic", kCompute, View(kGBufferNormalFormat));
        r->BindTextureUAV(p, pass.emission, "emission", kCompute, View(pass.emissionFormat));
        if (check)
            r->BindTextureUAV(p, writes, "writes", kCompute, View(kID));
    };
    renderer->CreatePass(
        "Material classify", kQueue, 0u,
        [=](PassHandle p, Renderer* r)
        {
            auto shader = check ? "Data/Shaders/ECSMaterialClassify_Check.spv" : "Data/Shaders/ECSMaterialClassify.spv";
            r->BindShader(p, kCS, "main", r->GetApplication()->ResolveRelativePathBase(shader));
            visibility(p, r);
            outputs(p, r);
            r->BindBufferUnordered(p, pass.counts, kCompute, "counts");
            r->BindBufferUnordered(p, tiles, kCompute, "tiles");
            r->BindPushConstant(p, kCS, 0, sizeof(uint64_t));
        },
        [=](PassHandle p, Renderer* r, RHICommandList* cmd)
        {
            r->CmdSetPipeline(p, cmd);
            r->CmdSetPushConstant(p, cmd, kCS, 0, gpu.scene->GetRasterMaterialAddress());
            cmd->Dispatch(grid.x, grid.y, 1);
        });
    renderer->CreatePass(
        "Material dispatch setup", kQueue, 0u,
        [=](PassHandle p, Renderer* r)
        {
            r->BindShader(p, kCS, "main",
                          r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSMaterialArgs.spv"));
            r->BindBufferStorageRead(p, pass.counts, kCompute, "counts");
            r->BindBufferUnordered(p, commands, kCompute, "commands");
        },
        [](PassHandle p, Renderer* r, RHICommandList* cmd)
        {
            r->CmdSetPipeline(p, cmd);
            cmd->Dispatch(1, 1, 1);
        });
    // Register both built-ins once. Changing a material can activate a previously empty bin
    // without rebuilding the graph. A zero-width indirect command launches no workgroups.
    auto resolve = [=](uint32_t program, char const* label, char const* shader)
    {
        renderer->CreatePass(
            label, kQueue, 0u,
            [=](PassHandle p, Renderer* r)
            {
                r->BindShader(p, kCS, "main", r->GetApplication()->ResolveRelativePathBase(shader),
                              AsBytes(AsSpan(pass.flags)));
                visibility(p, r);
                geometry(p, r);
                outputs(p, r);
                r->BindBufferIndirectRead(p, commands);
                r->BindBufferStorageRead(p, pass.counts, kCompute, "counts");
                r->BindBufferStorageRead(p, tiles, kCompute, "tiles");
                r->BindBufferStorageRead(p, gpu.materialBuffer, kCompute, "materials");
                r->BindTextureSampler(p, pass.sampler, "textureSampler");
                r->BindDescriptorSetRead(p, "gTextures2D", gpu.textures2D->GetDescriptorSetLayout());
            },
            [=](PassHandle p, Renderer* r, RHICommandList* cmd)
            {
                r->CmdSetPipeline(p, cmd);
                r->CmdBindDescriptorSet(p, cmd, "gTextures2D", gpu.textures2D->GetDescriptorSet());
                cmd->DispatchIndirect(r->DerefResource(commands).Get<RHIBuffer*>(), program * kCommandSize);
            });
    };
    resolve(kRasterStandard, "Material resolve [Standard]",
            check ? "Data/Shaders/ECSMaterialResolve_Check.spv" : "Data/Shaders/ECSMaterialResolve.spv");
    resolve(kRasterUnlit, "Material resolve [Unlit]",
            check ? "Data/Shaders/ECSMaterialResolve_UnlitCheck.spv" : "Data/Shaders/ECSMaterialResolve_Unlit.spv");
    if (pass.debug)
        renderer->CreatePass(
            "Material debug", kQueue, 0u,
            [=](PassHandle p, Renderer* r)
            {
                r->BindShader(p, kCS, "main",
                              r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSMaterialDebug.spv"));
                r->BindBufferUniform(p, pass.globals, kCompute, "globalParams");
                r->BindTextureSRV(p, pass.visibility, "visibility", kCompute, View(kID));
                r->BindTextureSRV(p, writes, "writes", kCompute, View(kID));
                r->BindTextureUAV(p, pass.base, "debugOutput", kCompute, View(kColor));
            },
            std::move(fullscreen));
}
