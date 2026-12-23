#include "Grid.hpp"
#include <algorithm>
#include <cmath>

namespace Froxel
{
    constexpr auto kFormat = RHIResourceFormat::R16G16B16A16SignedFloat;
    constexpr auto kCompute = RHIPipelineStageBits::ComputeShader;
    constexpr auto kCS = RHIShaderStageBits::Compute;

    FroxelGrid MakeGrid(RHIExtent2D extent, uint32_t tileSize, uint32_t slices, float range)
    {
        CHECK(extent.x && extent.y);
        tileSize = std::clamp(tileSize, 4u, 128u);
        slices = std::clamp(slices, 1u, 256u);
        range = std::isfinite(range) ? std::clamp(range, .01f, 1e5f) : 48.f;
        // Bound both 3D image dimensions and allocation size on very large render targets.
        for (;; tileSize *= 2)
        {
            auto x = 1 + (extent.x - 1) / tileSize, y = 1 + (extent.y - 1) / tileSize;
            if (x <= 256 && y <= 256 && uint64_t(x) * y * slices <= 8u * 1024 * 1024)
                return {x, y, slices, range};
        }
    }

    RHITextureViewDesc View()
    {
        return {
            .format = kFormat, .dimension = RHITextureDimension::E3D, .range = RHITextureSubresourceRange::Create()};
    }

    Field Allocate(Renderer* r, RHIExtent2D extent, FroxelSettings const& cfg)
    {
        const auto grid = MakeGrid(extent, cfg.tileSize, cfg.slices, cfg.range);
        RHITextureDesc desc{.dimension = RHITextureDimension::E3D,
                            .usage = RHITextureUsageBits::SampledImage | RHITextureUsageBits::StorageImage |
                                RHITextureUsageBits::TransferSource,
                            .extent = {grid.width, grid.height, grid.slices},
                            .format = kFormat};
        constexpr auto clamp = RHIDeviceSampler::SamplerDesc::AddressMode::ClampToEdge;
        return {{grid, cfg.display, std::min(grid.slices - 1, cfg.slice), cfg.slab, cfg.lighting},
                r->CreateResource("Froxel source and extinction", desc),
                r->CreateResource("Froxel radiance and transmittance", desc),
                r->CreateSampler({.addressMode = {.u = clamp, .v = clamp, .w = clamp}})};
    }

    void Integrate(Renderer* renderer, ResourceHandle globals, Field field)
    {
        renderer->CreatePass(
            "Froxel integration", RHIDeviceQueueType::Graphics, 0,
            [=](PassHandle p, Renderer* r)
            {
                r->BindShader(p, kCS, "main",
                              r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSFroxelIntegrate.spv"));
                r->BindBufferUniform(p, globals, kCompute, "globalParams");
                r->BindTextureSRV(p, field.cells, "fogCells", kCompute, View());
                r->BindTextureUAV(p, field.integral, "fogIntegral", kCompute, View());
                r->BindPushConstant(p, kCS, 0, sizeof(FroxelPush));
            },
            [=](PassHandle p, Renderer* r, RHICommandList* cmd)
            {
                r->CmdSetPipeline(p, cmd);
                r->CmdSetPushConstant(p, cmd, kCS, 0, field.params);
                r->CmdDispatch(p, cmd, {field.params.grid.width, field.params.grid.height, 1});
            });
    }

    void BindField(Renderer* r, PassHandle p, Field field, RHIPipelineStage stage)
    {
        r->BindTextureSRV(p, field.integral, "fogIntegral", stage, View());
        r->BindTextureSampler(p, field.sampler, "gridSampler");
    }

    void Composite(Renderer* renderer, RendererOutputs const& input, RendererOutputs& output, Field field)
    {
        output.fogGrid = field.params.grid;
        output.fogCells = field.cells;
        output.fogIntegral = field.integral;
        renderer->CreatePass(
            "Froxel composite", RHIDeviceQueueType::Graphics, 0,
            [=](PassHandle p, Renderer* r)
            {
                r->BindShader(p, kCS, "main",
                              r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSFroxelComposite.spv"));
                BindField(r, p, field, kCompute);
                r->BindTextureSRV(p, field.cells, "fogCells", kCompute, View());
                r->BindBufferUniform(p, input.globalUBO, kCompute, "globalParams");
                r->BindTextureSRV(p, input.depth, "sceneDepth", kCompute,
                                  {.format = RHIResourceFormat::D32SignedFloat,
                                   .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
                RHITextureViewDesc color{.format = input.aovFormat, .range = RHITextureSubresourceRange::Create()};
                r->BindTextureSRV(p, input.diffuse, "inputDiffuse", kCompute, color);
                r->BindTextureSRV(p, input.specular, "inputSpecular", kCompute, color);
                r->BindTextureUAV(p, output.diffuse, "diffuse", kCompute, color);
                r->BindTextureUAV(p, output.specular, "specular", kCompute, color);
                r->BindPushConstant(p, kCS, 0, sizeof(FroxelPush));
            },
            [=](PassHandle p, Renderer* r, RHICommandList* cmd)
            {
                r->CmdSetPipeline(p, cmd);
                r->CmdSetPushConstant(p, cmd, kCS, 0, field.params);
                r->CmdDispatch(p, cmd, {input.extent.x, input.extent.y, 1});
            });
    }
} // namespace Froxel
