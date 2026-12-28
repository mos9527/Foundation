#include "GTAO.hpp"
#include "../Shaders/RasterParams.h"
#include <Core/Hash.hpp>

constexpr RHIResourceFormat kGBufferNormalFormat = RHIResourceFormat::A2B10G10R10Unorm;
constexpr RHIResourceFormat kAOFormat = RHIResourceFormat::R16Unorm;

static ResourceHandle AccumulateGTAO(RasterFeatureContext const& ctx, GTAOConfig const* config,
                                     ResourceHandle raw, RHITextureDesc desc)
{
    auto* renderer = ctx.renderer;
    auto ao = renderer->CreateTemporalResource("GTAO history", desc);
    desc.format = RHIResourceFormat::R32Uint;
    desc.arrayLayers = 2;
    auto surface = renderer->CreateTemporalResource("GTAO receiver history", desc);
    renderer->CreatePass("GTAO temporal reconstruction", RHIDeviceQueueType::Compute, 0,
        [=](PassHandle p, Renderer* r)
        {
            constexpr auto stage = RHIPipelineStageBits::ComputeShader;
            auto color = RHITextureSubresourceRange::Create();
            RHITextureViewDesc signal{.format = kAOFormat, .range = color};
            RHITextureViewDesc receiver{.format = desc.format, .dimension = RHITextureDimension::E2DArray,
                .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color, 0, 1, 0, 2)};
            r->BindShader(p, RHIShaderStageBits::Compute, "main",
                          r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSGTAOTemporal.spv"));
            r->BindPushConstant(p, RHIShaderStageBits::Compute, 0, sizeof(uint32_t));
            r->BindBufferUniform(p, ctx.globalUBO, stage, "globalParams");
            r->BindBufferStorageRead(p, ctx.instanceBuffer, stage, "instances");
            r->BindBufferStorageRead(p, ctx.previousPoseBuffer, stage, "previousPoses");
            r->BindTextureSRV(p, ctx.motionVectors, "motion", stage,
                              {.format = RHIResourceFormat::R16G16SignedFloat, .range = color});
            r->BindTextureSRV(p, ctx.instanceID, "instanceID", stage, {.format = RHIResourceFormat::R32Uint, .range = color});
            r->BindTextureSRV(p, ctx.gbuffer1, "RT1", stage, {.format = kGBufferNormalFormat, .range = color});
            r->BindTextureSRV(p, ctx.depth, "depth", stage, {.format = RHIResourceFormat::D32SignedFloat,
                .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
            r->BindTextureSRV(p, raw, "currentAO", stage, signal);
            r->BindTextureSRV(p, ao.Previous(), "prevAO", stage, signal);
            r->BindTextureSRV(p, surface.Previous(), "prevSurface", stage, receiver);
            r->BindTextureUAV(p, ao.Current(), "nextAO", stage, signal);
            r->BindTextureUAV(p, surface.Current(), "nextSurface", stage, receiver);
        },
        [=, frame = UINT64_MAX, previous = UINT32_MAX, key = uint64_t{}](PassHandle p, Renderer* r, RHICommandList* cmd) mutable
        {
            auto const& u = *ctx.globals;
            auto next = Core::FNV1a64(ctx.gpu->GetReprojectionHistoryKey(), u.ptDenoiseHistoryEpoch,
                u.cameraProjection, u.zNear, u.cameraTanHalfFov.x, u.cameraTanHalfFov.y, u.proj[2][2], u.proj[3][2],
                config->radiusPixels, config->radiusWorld, config->intensity, config->bias,
                config->directionCount, config->stepCount);
            uint32_t valid = frame != UINT64_MAX && frame + 1 == r->GetFrame() && u.frameNumber != 0 &&
                previous + 1 == u.frameNumber && key == next && r->IsPreviousValid(ao) && r->IsPreviousValid(surface);
            frame = r->GetFrame();
            previous = u.frameNumber;
            key = next;
            r->CmdSetPipeline(p, cmd);
            r->CmdSetPushConstant(p, cmd, RHIShaderStageBits::Compute, 0, valid);
            r->CmdDispatch(p, cmd, desc.extent);
        });
    return ao.Current();
}

void GTAOFeatureCallback(RasterFeatureContext& ctx, void const* configPtr)
{
    CHECK(configPtr);
    auto* config = static_cast<GTAOConfig const*>(configPtr);
    auto* renderer = ctx.renderer;
    CHECK(ctx.globalUBO != kInvalidHandle && ctx.gbuffer1 != kInvalidHandle &&
          ctx.depth != kInvalidHandle && ctx.screenHiZ != kInvalidHandle);
    uint32_t w = ctx.extent.x;
    uint32_t h = ctx.extent.y;
    uint32_t halfW = std::max((w + 1u) / 2u, 1u);
    uint32_t halfH = std::max((h + 1u) / 2u, 1u);
    RHITextureDesc halfDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                            .extent = {halfW, halfH, 1}, .format = kAOFormat};
    auto raw = renderer->CreateResource("GTAO Half", halfDesc);
    auto AO = renderer->CreateResource(
        "GTAO",
        RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                       .extent = {w, h, 1},
                       .format = kAOFormat});

    renderer->CreatePass(
        "GTAO", RHIDeviceQueueType::Compute, 0u,
        [=](PassHandle self, Renderer* r)
        {
            r->BindShader(self, RHIShaderStageBits::Compute, "main",
                          r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSGTAO.spv"));
            r->BindBufferUniform(self, ctx.globalUBO, RHIPipelineStageBits::ComputeShader, "globalParams");
            r->BindTextureSRV(
                self, ctx.gbuffer1, "RT1", RHIPipelineStageBits::ComputeShader,
                RHITextureViewDesc{.format = kGBufferNormalFormat, .range = RHITextureSubresourceRange::Create()});
            r->BindTextureSRV(
                self, ctx.screenHiZ, "linearDepth", RHIPipelineStageBits::ComputeShader,
                RHITextureViewDesc{.format = RHIResourceFormat::R32SignedFloat,
                                   .range = RHITextureSubresourceRange::Create()});
            r->BindTextureUAV(self, raw, "aoOutput", RHIPipelineStageBits::ComputeShader,
                              RHITextureViewDesc{.format = kAOFormat, .range = RHITextureSubresourceRange::Create()});
            r->BindPushConstant(self, RHIShaderStageBits::Compute, 0, sizeof(GTAOPushConstants));
        },
        [=](PassHandle self, Renderer* r, RHICommandList* cmd)
        {
            GTAOPushConstants push{
                .radiusPixels = config->radiusPixels,
                .radiusWorld = config->radiusWorld,
                .intensity = config->intensity,
                .bias = config->bias,
                .directionCount = config->directionCount,
                .stepCount = config->stepCount,
            };
            r->CmdSetPipeline(self, cmd);
            r->CmdSetPushConstant(self, cmd, RHIShaderStageBits::Compute, 0, push);
            r->CmdDispatch(self, cmd, {halfW, halfH, 1});
        });

    // Both the standalone upsample and the fused APV lookup consume the same filtered grid.
    auto halfAO = ctx.motionVectors != kInvalidHandle ? AccumulateGTAO(ctx, config, raw, halfDesc) : raw;
    ctx.gtaoUpsample = renderer->CreatePass(
        "GTAO Upsample", RHIDeviceQueueType::Compute, 0u,
        [=](PassHandle self, Renderer* r)
        {
            r->BindShader(self, RHIShaderStageBits::Compute, "main",
                          r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSGTAOUpsample.spv"));
            r->BindBufferUniform(self, ctx.globalUBO, RHIPipelineStageBits::ComputeShader, "globalParams");
            r->BindTextureSRV(self, ctx.gbuffer1, "RT1", RHIPipelineStageBits::ComputeShader,
                              {.format = kGBufferNormalFormat, .range = RHITextureSubresourceRange::Create()});
            r->BindTextureSRV(self, halfAO, "halfAO", RHIPipelineStageBits::ComputeShader,
                              RHITextureViewDesc{.format = kAOFormat, .range = RHITextureSubresourceRange::Create()});
            r->BindTextureSRV(
                self, ctx.depth, "depth", RHIPipelineStageBits::ComputeShader,
                RHITextureViewDesc{.format = RHIResourceFormat::D32SignedFloat,
                                   .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
            r->BindTextureUAV(self, AO, "aoOutput", RHIPipelineStageBits::ComputeShader,
                              RHITextureViewDesc{.format = kAOFormat, .range = RHITextureSubresourceRange::Create()});
        },
        [=](PassHandle self, Renderer* r, RHICommandList* cmd)
        {
            r->CmdSetPipeline(self, cmd);
            r->CmdDispatch(self, cmd, {w, h, 1});
        });

    ctx.ambientOcclusion = AO;
    ctx.ambientFormat = kAOFormat;
    ctx.gtaoHalf = halfAO;
}
