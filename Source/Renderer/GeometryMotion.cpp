#include "Renderer.hpp"
#include <RenderUtils/PSFullscreen.hpp>

ResourceHandle BuildGeometryMotionVectors(Renderer* renderer, RendererResources const& gpu, RendererOutputs const& view)
{
    if (view.motionVectors != kInvalidHandle)
        return view.motionVectors;
    auto const extent = view.extent;
    auto const color = RHITextureSubresourceRange::Create();
    RHITextureViewDesc const motionView{.format = RHIResourceFormat::R16G16SignedFloat, .range = color};
    RHITextureViewDesc const depthView{.format = RHIResourceFormat::D32SignedFloat,
                                       .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)};
    auto motion = renderer->CreateResource("Screen motion vectors",
        RHITextureDesc{.usage = RHITextureUsageBits::RenderTarget | RHITextureUsageBits::SampledImage |
                                RHITextureUsageBits::TransferSource,
                       .extent = {extent.x, extent.y, 1}, .format = motionView.format});
    Foundation::RenderUtils::createPSFullscreenPassRTV(renderer, "Camera and instance motion vectors", motion, motionView, extent,
        [=](PassHandle pass, Renderer* r)
        {
            r->BindShader(pass, RHIShaderStageBits::Fragment, "main",
                          r->GetApplication()->ResolveRelativePathBase("Data/Shaders/EPSCameraMotion.spv"));
            r->BindTextureSRV(pass, view.depth, "sceneDepth", RHIPipelineStageBits::FragmentShader, depthView);
            r->BindBufferUniform(pass, view.globalUBO, RHIPipelineStageBits::FragmentShader, "globalParams");
            r->BindTextureSRV(pass, view.instanceID, "sceneID", RHIPipelineStageBits::FragmentShader,
                              {.format = RHIResourceFormat::R32Uint, .range = color});
            r->BindBufferStorageRead(pass, gpu.instanceBuffer, RHIPipelineStageBits::FragmentShader, "instances");
            r->BindBufferStorageRead(pass, gpu.previousPoseBuffer, RHIPipelineStageBits::FragmentShader, "previousPoses");
        }, FRecordDefault{});
    if (!gpu.hasDynamicGeometry)
        return motion;

    // Select the frontmost tracked triangle for each primary instance without modifying
    // the renderer's depth. PT primary samples may be jittered relative to these raster samples.
    auto drawDepth = renderer->CreateResource("Deformation motion depth",
        RHITextureDesc{.usage = RHITextureUsageBits::DepthStencil,
                       .extent = {extent.x, extent.y, 1}, .format = depthView.format});
    renderer->CreatePass("Deformation motion vectors", RHIDeviceQueueType::Graphics, 0u,
        [=](PassHandle pass, Renderer* r)
        {
            auto shader = r->GetApplication()->ResolveRelativePathBase("Data/Shaders/EGeometryMotion.spv");
            r->BindShader(pass, RHIShaderStageBits::Vertex, "vertMain", shader);
            r->BindShader(pass, RHIShaderStageBits::Fragment, "fragMain", shader);
            r->BindBufferUniform(pass, view.globalUBO, RHIPipelineStageBits::AllGraphics, "globalParams");
            r->BindBufferStorageRead(pass, gpu.instanceBuffer, RHIPipelineStageBits::VertexShader, "instances");
            r->BindBufferStorageRead(pass, gpu.previousPoseBuffer, RHIPipelineStageBits::VertexShader, "previousPoses");
            r->BindBufferStorageRead(pass, gpu.dynamicPrimitiveBuffer, RHIPipelineStageBits::VertexShader, "dynamicPrimitives");
            r->BindTextureSRV(pass, view.depth, "sceneDepth", RHIPipelineStageBits::FragmentShader, depthView);
            r->BindTextureSRV(pass, view.instanceID, "sceneID", RHIPipelineStageBits::FragmentShader,
                              {.format = RHIResourceFormat::R32Uint, .range = color});
            r->BindPushConstant(pass, RHIShaderStageBits::Vertex, 0, sizeof(uint32_t));
            r->BindTextureRTV(pass, motion, motionView);
            r->BindTextureDSV(pass, drawDepth, depthView);
            using Rasterizer = RHIPipelineState::PipelineStateDesc::Rasterizer;
            r->PassSetRasterizerFlags(pass, {.cullMode = Rasterizer::CullNone}, {});
        },
        [=](PassHandle pass, Renderer* r, RHICommandList* cmd)
        {
            r->CmdBeginGraphics(pass, cmd, extent, {{{RHIAttachmentLoadOp::Load}}},
                                {RHIAttachmentLoadOp::Clear, {0.0f, 0}});
            r->CmdSetPipeline(pass, cmd);
            cmd->SetViewport(0, 0, extent.x, extent.y, 0, 1, true).SetScissor(0, 0, extent.x, extent.y);
            for (auto const& draw : gpu.scene->GetGeometryHistoryDraws())
            {
                r->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Vertex, 0, draw.instanceIndex);
                cmd->Draw(draw.indexCount);
            }
            cmd->EndGraphics();
        });
    return motion;
}
