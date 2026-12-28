#include <Asset/Importer/Texture.hpp>
#include "View.hpp"
#include <RenderUtils/PSFullscreen.hpp>
#include <Renderer/FSR.hpp>
#include <Renderer/ProgressivePathtracer.hpp>
#include <Renderer/Rasterizer.hpp>
#include <Renderer/RealtimePathtracer.hpp>

namespace Editor
{

    bool CameraView::Supports(Display mode) const
    {
        switch (mode)
        {
        case Display::Diffuse:
        case Display::Specular:
            return pipeline != Pipeline::Raster;
        case Display::MotionVectors:
            return pipeline != Pipeline::Progressive;
        case Display::DirectDenoiser:
        case Display::RTDirect:
        case Display::RTVisibility:
            return pipeline == Pipeline::Raster && (!graph || graph->GetDevice()->GetCapabilities().raytracingInline);
        case Display::NEEATCoverage:
        case Display::NEEATLight:
        case Display::NEEATShare:
            if (pipeline != Pipeline::Raster) return config.ptNEEAT;
            return config.rasterNEEAT && config.EffectiveRasterLocalLightPeriod() &&
                   (config.viewFlags & ViewFlagsBits::EnableRasterRTShadows) &&
                   (!graph || graph->GetDevice()->GetCapabilities().raytracingInline);
        case Display::Meshlet:
        case Display::VisibilityBuffer:
        case Display::Overdraw:
        case Display::LightTiles:
        case Display::Matcap:
            return pipeline == Pipeline::Raster;
        case Display::SHARCGrid:
        case Display::SHARCOccupancy:
        case Display::SHARCRadiance:
            return pipeline == Pipeline::Realtime && config.ptSharc;
        default:
            return true;
        }
    }
    void CameraView::SetPipeline(Pipeline next)
    {
        if (next == pipeline)
            return;
        engineOutputs[int(pipeline)] = display;
        pipeline = next;
        documentPipeline.reset();
        display = Supports(engineOutputs[int(next)]) ? engineOutputs[int(next)] : Display::Rendered;
        rebuild = true;
    }
    static bool UsesLighting(Display mode)
    {
        return mode == Display::Rendered || mode == Display::Diffuse || mode == Display::Specular ||
            IsNEEATDisplay(mode);
    }
    void CameraView::SetDisplay(Display next)
    {
        if (next == display || !Supports(next))
            return;
        const bool lightingChanged = UsesLighting(display) != UsesLighting(next);
        rebuild |= pipeline == Pipeline::Raster || next == Display::MotionVectors ||
            display == Display::MotionVectors || (pipeline == Pipeline::Realtime && config.ptDenoise && lightingChanged);
        // Lighting diagnostics inspect the same trace. Preserve progressive accumulation.
        reset |= lightingChanged || !UsesLighting(next);
        display = next;
        if (pipeline != Pipeline::Raster)
            ubo.dbgViewFlags = outputs[int(next)].flag;
    }
    void SubmitEditorGraph(Renderer& graph)
    {
        // The next graph may access the shared scene or viewport images on either queue.
        auto* device = graph.GetDevice();
        RHIDeviceQueue* queues[] = {device->GetDeviceQueue(RHIDeviceQueueType::Graphics),
                                    device->GetDeviceQueue(RHIDeviceQueueType::Compute)};
        graph.ExecuteFrame();
        graph.EndExecute({queues, queues[0] == queues[1] ? 1u : 2u});
    }
    void CameraView::Destroy()
    {
        if (image)
            ImGui_ImplFoundation_RemoveImage(image);
        image = 0;
        imageView.Reset();
        graph.reset();
        builtLightmap.reset();
        if (stillImage)
        {
            stillImage->pixels.png.Reset();
            stillImage->pixels.hdr.Reset();
        }
        lightGizmoUploads.clear();
        probeUploads.clear();
        metricUpload.Reset();
        probeMarkers.clear();
        selectionUploads.clear();
        selectionAddress = selectionWordCount = 0;
        lightGizmos.clear();
        meterReadback = kInvalidHandle;
        frameMeter = {};
        meterReading = {};
        CancelPick();
        pressedGizmoNode = -1;
        graphCanvas = {};
        profileLayout = {};
        profile.clear();
        historyCount = historyIndex = 0;
        frameGPU = frameCPU = 0;
        passes.clear();
        edges.clear();
        memory.clear();
        times.clear();
    }
    bool CameraView::UsesFSR(Scene const& scene) const
    {
        if (!FOUNDATION_WITH_FSR || !enableFSR || pipeline == Pipeline::Progressive || display != Display::Rendered ||
            stillImage || bypassPost ||
            (pipeline == Pipeline::Raster && !LightmapView() && config.probeDebug && scene.gpu->GetProbeVolumeCount()))
            return false;
        Transform pose;
        return ResolveCamera(scene, pose).projection == int(CameraProjection::Perspective);
    }
    void CameraView::BindOverlay(PassHandle pass, Renderer* renderer, ResourceHandle target, const char* shaderPath) const
    {
        auto shader = renderer->GetApplication()->ResolveRelativePathBase(shaderPath);
        const uint32_t outputPQ = hdrOutput;
        renderer->BindShader(pass, RHIShaderStageBits::Vertex, "vertMain", shader, AsBytes(AsSpan(outputPQ)));
        renderer->BindShader(pass, RHIShaderStageBits::Fragment, "fragMain", shader, AsBytes(AsSpan(outputPQ)));
        renderer->BindTextureRTV(pass, target,
                                 {.format = Postprocess::GetPostprocessOutputFormat(hdrOutput),
                                  .range = RHITextureSubresourceRange::Create()},
                                 RHIPipelineState::PipelineStateDesc::Attachment::Blending::GetAlphaBlending());
    }

    void CameraView::Build(RHIApplicationScopedHandle<RHIDevice> const& device, PipelineCache& cache, JobSystem* jobs,
                           Scene& scene, RHIExtent2D size, RHIExtent2D presentation)
    {
        Destroy();
        // A saved scene or a bake preview can request raster even when the device only supports PT.
        if (pipeline == Pipeline::Raster && !device->GetCapabilities().meshShaders)
        {
            LOG(Editor, LogWarn, "Rasterizer requires mesh shaders. Using Progressive PT.");
            SetPipeline(Pipeline::Progressive);
            documentPipeline = Pipeline::Raster;
        }
        if (IsNEEATDisplay(display) && !Supports(display)) display = Display::Rendered;
        builtRasterQueues = scene.gpu->GetRasterQueueMask();
        builtRasterAdditive = scene.gpu->HasRasterAdditive();
        builtFSR = UsesFSR(scene);
        displayExtent = builtFSR && presentation.x ? presentation : size;
        if (metered.camera != sceneCamera)
            metered = {.camera = sceneCamera};
        extent = size;
        reset = true;
        rebuild = false;
        RendererDesc desc{.asyncCompute = true, .threadCount = 0, .sharedPipelineCache = &cache};
        graph = ConstructUnique<Renderer>(GLOBAL_ALLOC, desc, device, RHIDeviceHandle<RHISwapchain>{}, jobs,
                                          GLOBAL_ALLOC);
        auto* r = graph.get();
        selectionUploads.resize(r->GetFrameSwaps());
        r->BeginSetup();
        RendererConfig cfg = config;
        if (display != Display::Rendered || stillImage || bakeMode != BakeMode::APV ||
            (cfg.probeDebug >= 7 && (!probeMetrics || !scene.gpu->GetProbeVolumeCount())))
            cfg.probeDebug = 0;
        cfg.renderExtent = extent;
        cfg.temporalReconstruction = builtFSR;
        if (pipeline != Pipeline::Raster)
            cfg.viewFlags = 0u;
        const bool lighting = UsesLighting(display);
        const bool denoiserView = display == Display::DirectDenoiser;
        const bool directView = display == Display::RTDirect || display == Display::RTVisibility;
        if (!lighting)
        {
            // The raw RT outputs should trace the same shadow rays as the rendered view.
            cfg.viewFlags &= directView || denoiserView ? to_integer(kRasterShadowModifiers) : 0u;
            cfg.ptDenoise = false;
            cfg.rasterDenoise = denoiserView;
            if (denoiserView)
            {
                cfg.rasterNativeDirect = true;
                cfg.rasterDirectDebug = &directChannel;
            }
        }
        cfg.ptRenderPaused = &tracePaused;
        cfg.viewFlags |= outputs[int(display)].flag;
        ubo.energyCompensation = cfg.energyCompensation;
        ubo.dbgMaterialFlags = cfg.materialFlags;
        ubo.ptPrimaryLightVisibility = cfg.ptPrimaryLightVisibility;
        ubo.cameraHistoryFrame = UINT32_MAX;
        const bool matcap = display == Display::Matcap;
        uint32_t displayTexture;
        if (matcap)
        {
            auto& tex = scene.matcaps[matcapIndex];
            if (!tex.IsValid())
            {
                FTexture source(GLOBAL_ALLOC);
                LoadRGBA8(source, r->GetApplication()->ResolveRelativePathBase(kMatcaps[matcapIndex].path));
                CHECK(scene.gpu->Upload(source, tex, kMatcaps[matcapIndex].label, true) == GPUScene::Result::Ready);
            }
            displayTexture = tex.index;
        }
        else
        {
            const auto& entry = hdrOutput ? kViewLUTsHdr[hdrViewLUT] : kViewLUTsSdr[sdrViewLUT];
            auto& lut = scene.viewLUTs[entry.path];
            if (!lut.IsValid())
            {
                FTexture source(GLOBAL_ALLOC);
                LoadDDS(source, r->GetApplication()->ResolveRelativePathBase(entry.path));
                CHECK(scene.gpu->Upload(source, lut, entry.label, true) == GPUScene::Result::Ready);
            }
            displayTexture = lut.index;
        }
        ubo.dbgViewFlags = cfg.viewFlags;
        auto sampler =
            r->CreateSampler({.addressMode = {.u = RHIDeviceSampler::SamplerDesc::AddressMode::ClampToEdge,
                                              .v = RHIDeviceSampler::SamplerDesc::AddressMode::ClampToEdge,
                                              .w = RHIDeviceSampler::SamplerDesc::AddressMode::ClampToEdge}});
        auto res = CreateGPUSceneRendererResources(r, scene.gpu.get());
        // A hidden or collapsed volume may become visible while this graph is live.
        if (!scene.volumes.empty() && res.volumeBuffer == kInvalidHandle)
            res.volumeBuffer = r->CreateResource("Volume Buffer", scene.gpu->GetVolumeBuffer());
        res.accelerationStructuresPrepared = true;
        RendererOutputs out{};
        ResourceHandle sceneColorFromRaster = kInvalidHandle;
        builtPostDepthOfField = UsesPostDepthOfField(scene);
        switch (pipeline)
        {
        case Pipeline::Raster:
            {
                if (!stillImage)
                {
                    cfg.rasterPickActive = &pickLayers;
                    if (display != Display::Rendered || (cfg.probeDebug && res.probeVolumeBuffer != kInvalidHandle))
                        cfg.rasterDebugQueues = DebugQueues();
                }
                if (LightmapView() || (display == Display::VisibilityBuffer && bakeMode != BakeMode::APV && lightmap))
                {
                    res.probeVolumeBuffer = kInvalidHandle;
                    if (lightmap)
                        BindLightmap(cfg);
                    else
                        cfg.viewFlags = to_integer(ViewFlagsBits::BaseColor);
                    ubo.dbgViewFlags = cfg.viewFlags;
                }
                RasterFeature features[2];
                size_t count = 0;
                if (lighting && enableGTAO)
                    features[count++] = GTAOFeature(&gtao);
                if (lighting && enableTAA && !builtFSR)
                    features[count++] = TAAFeature(&taa);
                const bool needsSceneColor = (builtFSR || builtPostDepthOfField) && !enableMotionBlur;
                BuildRasterRenderGraph(r, &ubo, res, cfg, out, {features, count},
                                      needsSceneColor ? &sceneColorFromRaster : nullptr);
                if (cfg.probeDebug >= 7)
                    AddProbeMetricPass(out, res);
                break;
            }
        case Pipeline::Progressive:
            BuildProgressivePathTracerRenderGraph(r, &ubo, res, cfg, out);
            break;
        case Pipeline::Realtime:
            BuildRealtimePathTracerRenderGraph(r, &ubo, res, cfg, out);
            break;
        }
        const bool motionView = display == Display::MotionVectors;
        if (motionView)
            out.motionVectors = BuildGeometryMotionVectors(r, res, out);
        auto filtered = out;
        Postprocess::FeatureContext stack{r, res, filtered, sceneColorFromRaster};
        if (!matcap && !motionView && !directView && out.debugOutput == kInvalidHandle)
        {
            Postprocess::Feature features[5];
            size_t count = 0;
            // Keep the optional dispatch in the graph so inspecting a converged image preserves its samples.
            if (!stillImage)
                features[count++] = Postprocess::CameraMeterFeature(&frameMeter);
            if (enableMotionBlur)
                features[count++] = Postprocess::MotionBlurFeature(&motionBlur);
            if (builtPostDepthOfField)
                features[count++] = Postprocess::DepthOfFieldFeature();
            if (enableBloom)
                features[count++] = Postprocess::BloomFeature(&bloom);
#if FOUNDATION_WITH_FSR
            Postprocess::FSRConfig fsr{&ubo, displayExtent, &motionBlur.frameSeconds};
            if (builtFSR)
                features[count++] = Postprocess::FSRFeature(&fsr);
#endif
            Postprocess::BuildStack(stack, {features, count});
        }
        meterReadback = stack.cameraMeter;
        const auto sceneColor = stack.color;
        const auto glow = stack.bloom;
        const bool probeDiagnostic = cfg.probeDebug && out.debugOutput != kInvalidHandle;
        const bool probeLitPreview = pipeline == Pipeline::Raster && display == Display::Rendered && !stillImage &&
                                     !LightmapView() && !cfg.probeDebug && res.probeVolumeBuffer != kInvalidHandle;
        const uint32_t colorSource = probeDiagnostic ? EDITOR_PROBES : motionView ? EDITOR_MOTION :
            denoiserView ? (out.directDebug != kInvalidHandle ? EDITOR_DENOISER : EDITOR_NO_TRACE) :
            directView && out.directDiffuse == kInvalidHandle ? EDITOR_NO_TRACE :
            directView ? (display == Display::RTDirect ? EDITOR_DIRECT : EDITOR_VISIBILITY) :
            sceneColor != kInvalidHandle ? 2u :
            (filtered.diffuse != out.diffuse || filtered.specular != out.specular ? 1u : 0u);
        const auto format = Postprocess::GetPostprocessOutputFormat(hdrOutput);
        const uint32_t outputPQ = hdrOutput;
        size = displayExtent;
        auto final = r->CreatePersistentResource("Viewport color",
                                       RHITextureDesc{.usage = RHITextureUsageBits::RenderTarget |
                                                          RHITextureUsageBits::SampledImage |
                                                          RHITextureUsageBits::TransferSource,
                                                      .extent = {size.x, size.y, 1},
                                                      .format = format});
        auto range = RHITextureSubresourceRange::Create();
        const auto selectionIDs = out.pickInstanceID != kInvalidHandle ? out.pickInstanceID : out.instanceID;
        const auto selectionDepth = out.pickDepth != kInvalidHandle ? out.pickDepth : out.depth;
        auto* displayPool = matcap ? res.textures2D : res.textures3D;
        const char* displaySet = matcap ? "matcaps" : "gTextures3D";
        RenderUtils::createPSFullscreenPassRTV(
            r, "Viewport display", final, {.format = format, .range = range}, size,
            [=](PassHandle p, Renderer* g)
            {
                const char* shader = matcap ? "Data/Shaders/EditorMatcap.spv" : "Data/Shaders/EditorDisplay.spv";
                g->BindShader(p, RHIShaderStageBits::Fragment, "fragMain",
                              g->GetApplication()->ResolveRelativePathBase(shader), AsBytes(AsSpan(outputPQ)));
                if (matcap)
                {
                    g->BindTextureSRV(p, out.normalMetallic, "normalMetallic", RHIPipelineStageBits::FragmentShader,
                                      {.format = RHIResourceFormat::A2B10G10R10Unorm, .range = range});
                    g->BindTextureSRV(p, out.baseColorRoughness, "baseColorRoughness", RHIPipelineStageBits::FragmentShader,
                                      {.format = RHIResourceFormat::R8G8B8A8Unorm, .range = range});
                }
                else
                {
                    // The display shader can switch views without rebuilding the trace graph.
                    // Reuse existing storage bindings for the inactive shader branch.
                    auto grid = out.neeATFeedback;
                    g->BindBufferStorageRead(p, grid.IsValid() ? grid.Current() : res.instanceBuffer,
                                             RHIPipelineStageBits::FragmentShader, "neeCurrent");
                    g->BindBufferStorageRead(p, grid.IsValid() ? grid.Previous() : res.lightBuffer,
                                             RHIPipelineStageBits::FragmentShader, "neePrevious");
                    const bool debug = out.debugOutput != kInvalidHandle;
                    auto bindColor = [&](ResourceHandle handle, const char* name)
                    {
                        auto format = debug ? RHIResourceFormat::R8G8B8A8Unorm : out.aovFormat;
                        if (motionView)
                        {
                            format = RHIResourceFormat::R16G16SignedFloat;
                            handle = out.motionVectors;
                        }
                        else if (denoiserView && out.directDebug != kInvalidHandle)
                        {
                            format = kRasterSignalFormat;
                            handle = out.directDebug;
                        }
                        else if (directView && out.directDiffuse != kInvalidHandle)
                        {
                            format = kRasterSignalFormat;
                            handle = handle == out.specular ? out.directSpecular : out.directDiffuse;
                        }
                        g->BindTextureSRV(p, debug ? out.debugOutput : handle, name, RHIPipelineStageBits::FragmentShader,
                                          {.format = format, .range = range});
                    };
                    bindColor(out.diffuse, "diffuse");
                    bindColor(out.specular, "specular");
                    bindColor(sceneColor != kInvalidHandle ? sceneColor : filtered.diffuse, "processedColor");
                    bindColor(filtered.specular, "processedSpecular");
                    bindColor(glow != kInvalidHandle ? glow : out.diffuse, "bloom");
                }
                g->BindTextureSRV(p, selectionIDs, "ids", RHIPipelineStageBits::FragmentShader,
                                  {.format = RHIResourceFormat::R32Uint, .range = range});
                g->BindBufferUniform(p, out.globalUBO, RHIPipelineStageBits::FragmentShader, "globalParams");
                g->BindTextureSRV(p, out.depth, "depth", RHIPipelineStageBits::FragmentShader,
                                  {.format = RHIResourceFormat::D32SignedFloat,
                                   .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
                g->BindTextureSampler(p, sampler, "displaySampler");
                g->BindDescriptorSetRead(p, displaySet, displayPool->GetDescriptorSetLayout());
                g->BindPushConstant(p, RHIShaderStageBits::Fragment, 0, sizeof(DisplayPush));
            },
            [this, displayPool, displaySet, displayTexture, colorSource, glow, probeLitPreview,
             gridSize = out.neeATExtent, hasGrid = out.neeATFeedback.IsValid()]
            (PassHandle p, Renderer* g, RHICommandList* cmd)
            {
                g->CmdBindDescriptorSet(p, cmd, displaySet, displayPool->GetDescriptorSet());
                DisplayPush pc{outlineColor, gridColor, selectionWordCount, uint32_t(outputs[int(display)].flag),
                               displayTexture, encodeDebugSrgb, bypassPost && colorSource < EDITOR_MOTION ? 0u : colorSource,
                               !bypassPost && glow != kInvalidHandle ? bloom.intensity : 0.f,
                               DisplaySettings(), matcapBrightness, 0, selectionAddress};
                if (IsNEEATDisplay(display))
                {
                    pc.colorSource = !hasGrid ? EDITOR_NO_TRACE :
                        display == Display::NEEATCoverage ? EDITOR_NEE_COVERAGE :
                        display == Display::NEEATLight ? EDITOR_NEE_LIGHT : EDITOR_NEE_SHARE;
                    // The history buffers keep rotating while progressive tracing is paused.
                    pc.diagnostic = uint32_t((g->GetFrame() - lastTraceFrame) & 1u);
                    pc.neeATExtent = gridSize.x | (gridSize.y << 16);
                }
                if (probeLitPreview)
                    pc.settings.Exposure += probeLitEV;
                if (builtLightmap)
                    pc.settings.Exposure += lightmapEV;
                g->CmdSetPushConstant(p, cmd, RHIShaderStageBits::Fragment, 0, pc);
            });
        auto publishImage = [&]
        {
            r->EndSetup();
            if (!stillImage || !stillImage->offline)
            {
                imageView = r->DerefResource(final).Get<RHITexture*>()->CreateTextureView({.format = format, .range = range});
                image = ImGui_ImplFoundation_AddImage(imageView.Get(), ImGuiImplFoundationImageSamplerLinear,
                    hdrOutput ? RHIColorSpace::Hdr10St2084 : RHIColorSpace::SrgbNonLinear);
            }
            Matrices(scene, scene.gpu->GetTLAS() != nullptr);
        };
        if (stillImage)
        {
            const size_t pixels = size_t(size.x) * size.y;
            RHIBufferDesc buffer{.resource = {.heap = RHIDeviceHeapType::Readback,
                                              .hostAccess = RHIResourceHostAccess::ReadWrite, .coherent = true},
                                 .usage = RHIBufferUsageBits::StorageBuffer, .size = pixels * sizeof(uint32_t)};
            auto& output = stillImage->pixels;
            output.extent = size;
            output.png = device->CreateBuffer(buffer);
            buffer.size = pixels * sizeof(float4);
            output.hdr = device->CreateBuffer(buffer);
            auto png = r->CreateResource("PNG readback", output.png.Get());
            auto hdr = r->CreateResource("HDR readback", output.hdr.Get());
            r->CreatePass(
                "Capture still image", RHIDeviceQueueType::Graphics, 0,
                [=](PassHandle p, Renderer* g)
                {
                    constexpr auto stage = RHIPipelineStageBits::ComputeShader;
                    g->MakePassUncullable(p);
                    g->BindShader(p, RHIShaderStageBits::Compute, "main",
                                  g->GetApplication()->ResolveRelativePathBase("Data/Shaders/EditorCaptureStill.spv"));
                    // The composite graph also samples the display texture after each still submission.
                    g->BindTextureSRV(p, final, "preview", stage | RHIPipelineStageBits::FragmentShader,
                                      {.format = format, .range = range});
                    RHITextureViewDesc aov{.format = out.aovFormat, .range = range};
                    g->BindTextureSRV(p, out.diffuse, "diffuse", stage, aov);
                    g->BindTextureSRV(p, out.specular, "specular", stage, aov);
                    g->BindBufferUnordered(p, png, stage, "png");
                    g->BindBufferUnordered(p, hdr, stage, "hdr");
                },
                [=, this](PassHandle p, Renderer* g, RHICommandList* cmd)
                {
                    if (stillImage->capture)
                    {
                        g->CmdSetPipeline(p, cmd);
                        g->CmdDispatch(p, cmd, {size.x, size.y, 1});
                    }
                });
            publishImage();
            return;
        }
        auto overlay = out;
        if (size.x != extent.x || size.y != extent.y)
        {
            overlay.depth = r->CreateResource("Viewport overlay depth", RHITextureDesc{
                .usage = RHITextureUsageBits::DepthStencil | RHITextureUsageBits::SampledImage,
                .extent = {size.x, size.y, 1}, .format = RHIResourceFormat::D32SignedFloat});
            RenderUtils::createPSDepthCopyPass(r, "Viewport overlay depth", out.depth, overlay.depth,
                                               size, RHIResourceFormat::D32SignedFloat);
        }
        r->CreatePass(
            "Focus plane guide", RHIDeviceQueueType::Graphics, 0,
            [=, this](PassHandle p, Renderer* g)
            {
                BindOverlay(p, g, final, "Data/Shaders/EditorFocusGuide.spv");
                RHITextureViewDesc depthView{.format = RHIResourceFormat::D32SignedFloat,
                    .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)};
                g->BindTextureDSV(p, overlay.depth, depthView, true);
                g->BindTextureSRV(p, overlay.depth, "sceneDepth", RHIPipelineStageBits::FragmentShader, depthView);
                g->BindBufferUniform(p, out.globalUBO,
                                      RHIPipelineStageBits::VertexShader | RHIPipelineStageBits::FragmentShader, "globalParams");
                g->BindPushConstant(p, RHIShaderStageBits::Vertex | RHIShaderStageBits::Fragment, 0, sizeof(FocusGuide));
                using State = RHIPipelineState::PipelineStateDesc;
                g->PassSetRasterizerFlags(p, {.cullMode = State::Rasterizer::CullNone},
                    {.depthTest = true, .depthWrite = false, .depthCompareOp = State::DepthStencil::GreaterEqual});
            },
            [this, size](PassHandle p, Renderer* g, RHICommandList* cmd)
            {
                if (focusGuide.centerAndFocus.w <= 0)
                    return;
                g->CmdSetPipeline(p, cmd);
                g->CmdSetPushConstant(p, cmd, RHIShaderStageBits::Vertex | RHIShaderStageBits::Fragment, 0, focusGuide);
                g->CmdBeginGraphics(p, cmd, size, {{{RHIAttachmentLoadOp::Load}}}, {RHIAttachmentLoadOp::Load});
                cmd->SetViewport(0, 0, size.x, size.y, 0, 1, true).SetScissor(0, 0, size.x, size.y).Draw(6);
                cmd->EndGraphics();
            });
        if (drawLightBVH && res.lightBVHNodeBuffer != kInvalidHandle)
        {
            r->CreatePass(
                "Light BVH bounds", RHIDeviceQueueType::Graphics, 0,
                [=, this](PassHandle p, Renderer* g)
                {
                    BindOverlay(p, g, final, "Data/Shaders/EditorLightBVH.spv");
                    g->BindBufferStorageRead(p, res.lightBVHNodeBuffer, RHIPipelineStageBits::VertexShader,
                                             "lightBVHNodes");
                    g->BindBufferUniform(p, out.globalUBO,
                                         RHIPipelineStageBits::VertexShader | RHIPipelineStageBits::FragmentShader,
                                         "globalParams");
                    g->BindTextureSRV(p, overlay.depth, "sceneDepth", RHIPipelineStageBits::FragmentShader,
                                      {.format = RHIResourceFormat::D32SignedFloat,
                                       .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
                    g->PassSetTopology(p, RHIPipelineState::PipelineStateDesc::LineList);
                    g->PassSetRasterizerFlags(p,
                                              {.cullMode = RHIPipelineState::PipelineStateDesc::Rasterizer::CullNone},
                                              {.depthTest = false, .depthWrite = false});
                },
                [=, this](PassHandle p, Renderer* g, RHICommandList* cmd)
                {
                    if (!ubo.lightBVHNodes.count)
                        return;
                    g->CmdSetPipeline(p, cmd);
                    g->CmdBeginGraphics(p, cmd, size, {{{RHIAttachmentLoadOp::Load}}});
                    cmd->SetViewport(0, 0, size.x, size.y, 0, 1, true)
                        .SetScissor(0, 0, size.x, size.y)
                        .Draw(ubo.lightBVHNodes.count * 64u);
                    cmd->EndGraphics();
                });
        }
        AddLightGizmoPass(final, overlay, sampler, scene);
        if (bakeMode == BakeMode::APV && res.probeVolumeBuffer != kInvalidHandle)
            AddProbeGizmoPass(final, overlay, res);
        auto pickVolumes = res.volumeBuffer;
        if (pickVolumes == kInvalidHandle)
            pickVolumes = r->CreateResource("Volume Buffer", scene.gpu->GetVolumeBuffer());
        readback = r->CreateResource("Picked object",
                                     RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Readback,
                                                                .hostAccess = RHIResourceHostAccess::ReadWrite,
                                                                .coherent = true},
                                                   .usage = RHIBufferUsageBits::StorageBuffer,
                                                   .size = 4 * sizeof(uint32_t)});
        r->CreatePass(
            "Pick object", RHIDeviceQueueType::Graphics, 0,
            [=, this](PassHandle p, Renderer* g)
            {
                g->MakePassUncullable(p);
                g->BindShader(p, RHIShaderStageBits::Compute, "main",
                              g->GetApplication()->ResolveRelativePathBase("Data/Shaders/EditorPickObject.spv"));
                g->BindTextureSRV(p, selectionIDs, "ids", RHIPipelineStageBits::ComputeShader,
                                  {.format = RHIResourceFormat::R32Uint, .range = range});
                g->BindTextureSRV(p, selectionDepth, "sceneDepth", RHIPipelineStageBits::ComputeShader,
                                  {.format = RHIResourceFormat::D32SignedFloat,
                                   .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
                g->BindBufferUniform(p, out.globalUBO, RHIPipelineStageBits::ComputeShader, "globalParams");
                g->BindBufferStorageRead(p, pickVolumes, RHIPipelineStageBits::ComputeShader, "volumes");
                g->BindBufferUnordered(p, readback, RHIPipelineStageBits::ComputeShader, "result");
                g->BindPushConstant(p, RHIShaderStageBits::Compute, 0, sizeof(PickPush));
            },
            [this](PassHandle p, Renderer* g, RHICommandList* cmd)
            {
                if (pickX < 0)
                    return;
                PickPush pick{{uint32_t(pickX), uint32_t(pickY)}, uint32_t(pickVolumeBounds),
                              assetDrop && !assetDrop->material ? std::max(.5f, distance) : 0.f};
                g->CmdSetPipeline(p, cmd);
                g->CmdSetPushConstant(p, cmd, RHIShaderStageBits::Compute, 0, pick);
                g->CmdDispatch(p, cmd, {1, 1, 1});
            });
        r->CreatePass(
            "Expose viewport to ImGui", RHIDeviceQueueType::Graphics, 0,
            [=](PassHandle p, Renderer* g)
            {
                g->BindTextureShaderRead(p, final, RHIPipelineStageBits::FragmentShader, range);
            },
            FRecordDefault{});
        publishImage();
        r->DbgGetGraph(passes, edges);
        graphCanvas.Layout(passes, edges);
        profileLayout.Build(*r, passes);
        r->DbgGetMemoryStatistics(memory);
    }
    Postprocess::UberSettings CameraSettings::DisplaySettings() const
    {
        Postprocess::UberSettings settings{};
        if (!bypassPost && enableVignette)
        {
            settings.vignetteIntensity = vignetteIntensity;
            settings.vignetteSmoothness = vignetteSmoothness;
        }
        if (!bypassPost && enableColorGrading)
        {
            settings.saturation = grading.saturation;
            settings.contrast = grading.contrast;
            const mat3 balance = Postprocess::WhiteBalanceMatrix(grading.temperature, grading.tint);
            const mat3 rows = transpose(grading.channelMixer * balance);
            settings.red = rows[0];
            settings.green = rows[1];
            settings.blue = rows[2];
        }
        settings.Exposure = ubo.camEV;
        return settings;
    }

    int CameraSettings::EffectiveProjection(int requested) const
    {
        if (pipeline != Pipeline::Progressive && !IsMatrixProjection(requested))
            return int(CameraProjection::Perspective);
        return requested;
    }
    bool CameraView::UsesPostDepthOfField(SceneData const& scene) const
    {
        auto const& activeLens = stillImage ? stillImage->camera.lens : sceneCamera >= 0 && sceneCamera < int(scene.cameras.size())
            ? scene.cameras[sceneCamera].lens : lens;
        return UsesLighting(display) && (activeLens.dof || AutoFocusActive(scene)) &&
            Postprocess::DepthOfFieldFeature().SupportsRenderer(pipeline);
    }
    bool CameraView::SupportsAutoFocus(SceneData const& scene) const
    {
        const int requested = stillImage ? stillImage->camera.projection : sceneCamera >= 0 && sceneCamera < int(scene.cameras.size())
            ? scene.cameras[sceneCamera].projection : projection;
        return pipeline != Pipeline::Progressive || requested == int(CameraProjection::Perspective);
    }
    bool CameraView::AutoFocusActive(SceneData const& scene) const
    {
        return meter.autoFocus && display == Display::Rendered && !bypassPost && SupportsAutoFocus(scene);
    }
    void CameraView::UpdateCameraMeter(SceneData const& scene)
    {
        if (stillImage)
            return;
        const auto previous = frameMeter;
        frameMeter = {.autoExposure = AutoExposureActive(), .autoFocus = AutoFocusActive(scene),
                      .histogram = meter.histogram && display == Display::Rendered, .focusPoint = meter.focusPoint};
        const bool sameCamera = metered.camera == sceneCamera;
        if (!sameCamera)
            metered = {.camera = sceneCamera};
        if (!frameMeter.autoExposure)
            metered.exposure.reset();
        if (!frameMeter.autoFocus)
            metered.focus.reset();
        // Offscreen graphs use one frame in flight. BeginExecute has already waited on its fence.
        if (!previous.Enabled() || !frameMeter.Enabled() || !sameCamera || meterReadback == kInvalidHandle)
            return;
        meterReading = *graph->DerefResource(meterReadback).Get<RHIBuffer*>()->Map<Postprocess::CameraMeterReading>();
        if (frameMeter.autoExposure && meterReading.luminance > 0 && std::isfinite(meterReading.luminance))
        {
            const float targetEV = std::clamp(std::log2(.18f / meterReading.luminance), -12.f, 12.f);
            float blend = adaptationHalfLife > 0.f
                ? 1.f - std::exp2(-ImGui::GetIO().DeltaTime / adaptationHalfLife) : 1.f;
            metered.exposure = std::lerp(metered.exposure.value_or(targetEV), targetEV, blend);
        }
        if (frameMeter.autoFocus && previous.autoFocus &&
            meterReading.focus > 0 && std::isfinite(meterReading.focus))
        {
            // Ignore sub-percent depth jitter so a stationary progressive view can converge.
            if (!metered.focus || std::abs(*metered.focus - meterReading.focus) > .01f * meterReading.focus)
                metered.focus = meterReading.focus;
        }
    }
    SceneCamera CameraSettings::ResolveCamera(SceneData const& scene, Transform& pose) const
    {
        if (sceneCamera >= 0 && sceneCamera < int(scene.cameras.size()))
        {
            auto c = scene.cameras[sceneCamera];
            c.projection = EffectiveProjection(c.projection);
            pose = Transform::FromMatrix(scene.nodes[c.node].world);
            pose.scale = float3(1);
            return c;
        }
        pose = OrbitPose();
        return {.node = -1,
                .fov = radians(fov),
                .nearClip = nearClip,
                .lens = lens,
                .projection = EffectiveProjection(projection),
                .orthoHalfSize = {0, orthoHalfHeight},
                .farClip = std::max(1000.f, distance * 64.f)};
    }
    void CameraView::SyncFraming(CameraFraming const& framing, bool cameraCut)
    {
        if (*this == framing)
            return;
        static_cast<CameraFraming&>(*this) = framing;
        ubo.accumulatedFrames = 0;
        reset |= cameraCut;
    }
    void CameraView::BindCamera(int camera)
    {
        if (camera >= 0)
            lastSceneCamera = camera;
        sceneCamera = camera;
        reset = true;
    }
    void CameraView::BeginNavigation(SceneData const& scene)
    {
        if (sceneCamera < 0)
            return;
        Transform pose;
        auto src = ResolveCamera(scene, pose);
        rotation = pose.rotation;
        fov = degrees(src.fov);
        nearClip = src.nearClip;
        projection = src.projection;
        if (projection == int(CameraProjection::Orthographic))
            orthoHalfHeight = src.OrthoHalfHeight(extent.y ? float(extent.x) / extent.y : 1.f);
        target = pose.position - rotation * float3(0, 0, distance);
        if (!documentOrbitLens)
            documentOrbitLens = lens;
        lens = src.lens;
        BindCamera(-1);
    }
    void CameraView::SetProjection(int next)
    {
        if (next != EffectiveProjection(next) || next == projection)
            return;
        float tanHalfFov = std::tan(radians(fov) * .5f);
        if (next == int(CameraProjection::Orthographic))
        {
            orthoHalfHeight = distance * tanHalfFov;
        }
        else if (EffectiveProjection(projection) == int(CameraProjection::Orthographic))
            distance = orthoHalfHeight / tanHalfFov;
        projection = next;
        reset = true;
    }
    void CameraView::SetOrbitSelection(SceneData const& scene, int node)
    {
        orbitPivot.reset();
        if (node >= 0)
            orbitPivot = float3(scene.nodes[node].world * float4(scene.GeometryCenter(node), 1));
    }
    void CameraView::Orbit(ImVec2 delta, bool keepEye)
    {
        auto next = normalize(angleAxis(-delta.x * .01f, float3(0, 1, 0)) * rotation *
                              angleAxis(-delta.y * .01f, float3(1, 0, 0)));
        if (keepEye)
        {
            float3 offset(0, 0, distance);
            target += rotation * offset - next * offset;
        }
        else if (orbitPivot)
        {
            // Rotate the camera's framing about the selection, preserving its position on screen.
            target = *orbitPivot + (next * conjugate(rotation)) * (target - *orbitPivot);
        }
        rotation = next;
        ubo.accumulatedFrames = 0;
    }
    void CameraView::Pan(ImVec2 delta, float viewportHeight)
    {
        float halfHeight = EffectiveProjection(projection) == int(CameraProjection::Orthographic)
            ? orthoHalfHeight
            : distance * std::tan(radians(fov) * .5f);
        target += rotation * float3(-delta.x, delta.y, 0) * (2.f * halfHeight / viewportHeight);
        ubo.accumulatedFrames = 0;
    }
    void CameraView::Zoom(float steps)
    {
        float& scale = EffectiveProjection(projection) == int(CameraProjection::Orthographic) ? orthoHalfHeight : distance;
        scale = std::clamp(scale * std::exp(-.12f * steps), .001f, 1e7f);
        ubo.accumulatedFrames = 0;
    }
    void CameraView::FrameCamera(Transform const& pose)
    {
        sceneCamera = -1;
        projection = 0;
        target = pose.position;
        rotation = pose.rotation;
        // The editor orbit puts the eye on local +Z. Leave room to see the camera frustum.
        distance = std::max(1.5f, nearClip * 2.f);
        reset = true;
    }
    mat4 CameraView::ProjectionMatrix(SceneCamera const& camera) const
    {
        float aspect = float(extent.x) / extent.y;
        if (camera.projection == int(CameraProjection::Orthographic))
        {
            float h = std::max(.00001f, camera.OrthoHalfHeight(aspect));
            return glm::orthoRH_ZO(-h * aspect, h * aspect, -h, h, camera.farClip, camera.nearClip);
        }
        return infinitePerspectiveRHReverseZ(camera.fov, aspect, std::max(.0001f, camera.nearClip));
    }

    void CameraView::Matrices(SceneData const& scene, bool hasTLAS)
    {
        Transform pose;
        auto camera = stillImage ? stillImage->camera : ResolveCamera(scene, pose);
        if (stillImage)
            pose = stillImage->pose;
        auto const& rot = pose.rotation;
        auto const& pos = pose.position;
        float nearPlane = camera.nearClip, vfov = camera.fov;
        const float baseEV = AutoExposureActive() ? metered.exposure.value_or(scene.exposure) : scene.exposure;
        ubo.camEV = baseEV + exposureOffset;
        ubo.dbgProbeEV = config.probeDebug == 4 ? probeIrradianceEV : config.probeDebug == 5 ? probeBakeEV : 0.f;
        ubo.cameraProjection = uint32_t(camera.projection);
        auto const& optics = camera.lens;
        const bool autoFocus = AutoFocusActive(scene);
        const float focus = autoFocus ? AutofocusDistance().value_or(optics.focus) : optics.focus;
        const float aperture = (optics.dof || autoFocus) && optics.fstop > 0
            ? .001f * optics.sensor / (4 * optics.fstop * std::tan(vfov * .5f)) : 0.f;
        if (pipeline == Pipeline::Progressive && (aperture != ubo.aperture || (aperture > 0 && focus != ubo.focalDistance)))
            ubo.accumulatedFrames = 0;
        ubo.focalDistance = focus;
        ubo.apertureBlades = optics.blades;
        ubo.apertureRotation = optics.bladeRotation;
        ubo.apertureRatio = optics.apertureRatio;
        ubo.aperture = aperture;
        mat4 proj = ProjectionMatrix(camera);
        if (camera.projection != int(CameraProjection::Orthographic))
            nearPlane = std::max(.0001f, nearPlane);
        float2 jitter{};
#if FOUNDATION_WITH_FSR
        if (builtFSR)
        {
            auto sample = Postprocess::FSRJitter(graph->GetFrame(), extent.x, displayExtent.x);
            jitter = sample * float2(2.f / extent.x, -2.f / extent.y);
        }
        else
#endif
        // Probe diagnostics bypass the temporal resolve, so keep their G-buffer samples stationary.
        if (pipeline == Pipeline::Raster && enableTAA && display == Display::Rendered &&
            (stillImage || LightmapView() || !config.probeDebug ||
             std::ranges::none_of(scene.probeRegions, [](auto& region) { return bool(region.field); })))
        {
            auto halton = [](uint32_t n, uint32_t base)
            {
                float v = 0, weight = 1;
                for (; n; n /= base)
                {
                    weight /= float(base);
                    v += float(n % base) * weight;
                }
                return v;
            };
            uint32_t index = ubo.accumulatedFrames % taa.sampleCount + 1;
            float2 sampleOffset = (float2(halton(index, 2), halton(index, 3)) - .5f) * taa.jitterSpread;
            // RELAX accepts samples within half a pixel of the center on each axis.
            bool screenTrace = (config.viewFlags & ViewFlagsBits::EnableRasterRTScreenReflections) ||
                               (config.viewFlags & ViewFlagsBits::EnableRasterRTScreenIndirect);
            bool rtShadows = (config.viewFlags & ViewFlagsBits::EnableRasterRTShadows) && hasTLAS &&
                             graph->GetDevice()->GetCapabilities().raytracingInline;
            if (FOUNDATION_WITH_NRD && config.rasterDenoise && (screenTrace || rtShadows))
                sampleOffset = glm::clamp(sampleOffset, -.5f, .5f);
            jitter = sampleOffset * 2.f / float2(extent.x, extent.y);
        }
        UpdateRendererCameraUBO(ubo, uint32_t(graph->GetFrame()), viewMatrixRHReverseZ(pos, rot), proj, jitter);
        ubo.camPosition = float4(pos, 0);
        ubo.camDirection = float4(rot * float3(0, 0, -1), 0);
        ubo.projPlanes = planeSymmetric(proj);
        ubo.zNear = nearPlane;
    }
    Optional<int> CameraView::FocusGuideCamera(SceneData const& scene, int selectedNode,
                                                    PhysicalLens const* editing) const
    {
        const int perspective = int(CameraProjection::Perspective);
        if (stillImage || sceneCamera >= int(scene.cameras.size()) ||
            (sceneCamera >= 0 ? scene.cameras[sceneCamera].projection : projection) != perspective)
            return {};

        int camera = sceneCamera;
        if (camera < 0 && editing != &lens && (editing || selectedNode >= 0))
            for (int i = 0; i < int(scene.cameras.size()); ++i)
            {
                auto const& c = scene.cameras[i];
                if ((editing ? &c.lens == editing : c.node == selectedNode) && c.projection == perspective && c.lens.dof)
                {
                    camera = i;
                    break;
                }
            }
        auto const& optics = camera >= 0 ? scene.cameras[camera].lens : lens;
        if ((!editing || editing == &optics) && ((camera == sceneCamera && AutoFocusActive(scene)) ||
                                                 (optics.dof && optics.focus > 0)))
            return camera;
        return {};
    }

    void CameraView::UpdateFocusGuide(SceneData const& scene, PhysicalLens const* editing)
    {
        focusGuide = {};
        if (!editing)
            return;
        auto source = FocusGuideCamera(scene, -1, editing);
        if (!source)
            return;
        Transform pose;
        auto camera = ResolveCamera(scene, pose);
        if (*source != sceneCamera)
        {
            camera = scene.cameras[*source];
            pose = Transform::FromMatrix(scene.nodes[camera.node].world);
        }
        float focus = *source == sceneCamera ? ubo.focalDistance : camera.lens.focus;
        float halfHeight = .9f * focus * std::tan(.5f * camera.fov);
        float halfWidth = halfHeight * float(extent.x) / extent.y;
        focusGuide.centerAndFocus = float4(pose.position + pose.rotation * float3(0, 0, -focus), focus);
        focusGuide.halfRight = float4(pose.rotation * float3(halfWidth, 0, 0), 0);
        focusGuide.halfUp = float4(pose.rotation * float3(0, halfHeight, 0), 0);
    }

    int CameraView::Render(Scene& scene, PhysicalLens const* editingLens, Span<const uint32_t> selectionMask,
                           bool repeatPlayPose)
    {
        motionBlur.frameSeconds = stillImage && stillImage->offline ? 1.f / 60.f : ImGui::GetIO().DeltaTime;
        scene.gpu->UpdateUBO(ubo);
        // Keep accumulated samples and denoiser history through residency changes.
        // Only switching the sampling policy or explicitly selecting a fixed mip invalidates them.
        const int materialMip = TracesPaths() ? scene.gpu->textureStreaming.PathTracingMip() : -1;
        reset |= TracesPaths() && ubo.ptMaterialMip != materialMip;
        ubo.ptMaterialMip = materialMip;
        if (reset || lastRevision != scene.revision)
        {
            ubo.accumulatedFrames = 0;
            if (reset)
                ++ubo.ptDenoiseHistoryEpoch;
            reset = false;
        }
        graph->BeginExecute();
        selectionWordCount = uint32_t(selectionMask.size());
        pickLayers = pickX >= 0 || selectionWordCount != 0;
        if (!selectionMask.empty())
        {
            // BeginExecute has retired this frame slot. Other submissions retain their own mask.
            auto& upload = selectionUploads[graph->GetSync()];
            size_t bytes = selectionMask.size_bytes();
            if (!upload || upload->mDesc.size < bytes)
                upload = graph->GetDevice()->CreateBuffer({.resource = {.heap = RHIDeviceHeapType::Upload,
                                                                        .hostAccess = RHIResourceHostAccess::WriteOnly,
                                                                        .coherent = true},
                                                           .usage = RHIBufferUsageBits::DeviceAddress,
                                                           .size = std::bit_ceil(bytes)});
            std::memcpy(upload->Map(), selectionMask.data(), bytes);
            selectionAddress = upload->GetBufferAddress();
        }
        UpdateCameraMeter(scene);
        Matrices(scene, scene.gpu->GetTLAS() != nullptr);
        UpdateFocusGuide(scene, editingLens);
        tracePaused = pipeline == Pipeline::Progressive && ubo.accumulatedFrames > 0 &&
            (repeatPlayPose || paused || AtSampleLimit());
        if (!tracePaused) lastTraceFrame = graph->GetFrame();
        if (pipeline == Pipeline::Progressive && !stillImage)
        {
            if (!ubo.accumulatedFrames)
                traceTimer.Start();
            else if (tracePaused)
                traceTimer.Pause();
            else
                traceTimer.Resume();
        }
        lastRevision = scene.revision;
        int picked = -2;
        if (pickSubmitted)
        {
            auto* result = graph->DerefResource(readback).Get<RHIBuffer*>()->Map<uint32_t>();
            auto id = result[0];
            picked = id < pickNodes.size() ? pickNodes[id] : -1;
            if (assetDrop)
            {
                if (!assetDrop->material)
                    assetDrop->point = {std::bit_cast<float>(result[1]), std::bit_cast<float>(result[2]),
                                        std::bit_cast<float>(result[3])};
                else if (id < assetDrop->slots.size())
                    assetDrop->slot = assetDrop->slots[id];
            }
        }
        float ns = 0;
        auto stamps = graph->DbgProfilePassTiming(graph->GetSync(), ns);
        times.resize(stamps.size() / 2);
        for (size_t i = 0; i < times.size(); i++)
            times[i] = stamps[2 * i + 1] >= stamps[2 * i] ? double(stamps[2 * i + 1] - stamps[2 * i]) * ns * 1e-6 : 0;
        if (!profilePaused && !stillImage && !stamps.empty())
        {
            uint64_t first = UINT64_MAX, last = 0;
            for (auto const& p : passes)
                if (p.used && p.handle < times.size() && stamps[p.handle * 2 + 1] > stamps[p.handle * 2])
                {
                    first = std::min(first, stamps[p.handle * 2]);
                    last = std::max(last, stamps[p.handle * 2 + 1]);
                }
            if (last > first)
            {
                profile.resize(times.size());
                frameGPU = float(double(last - first) * ns * 1e-6);
                frameCPU = ImGui::GetIO().DeltaTime * 1000.f;
                for (size_t i = 0; i < profile.size(); ++i)
                {
                    auto& p = profile[i];
                    p.start = times[i] > 0 ? float(double(stamps[2 * i] - first) * ns * 1e-6) : 0;
                    p.end = p.start + float(times[i]);
                    p.history[historyIndex] = float(times[i]);
                }
                historyIndex = (historyIndex + 1) % int(profile.front().history.size());
                historyCount = std::min(historyCount + 1, int(profile.front().history.size()));
            }
        }
        if (pickX >= 0)
        {
            pickNodes = scene.instanceNodes;
            if (assetDrop && assetDrop->material)
                for (auto const& instance : scene.instances)
                    if (scene.nodes[instance.node].visible)
                        assetDrop->slots.push_back(instance.documentID);
            if (pickVolumeBounds)
                pickNodes.insert(pickNodes.end(), scene.volumeNodes.begin(), scene.volumeNodes.end());
        }
        SubmitEditorGraph(*graph);
        pickSubmitted = pickX >= 0;
        pickX = -1;
        if (!tracePaused)
            ubo.accumulatedFrames += pipeline == Pipeline::Progressive ? ubo.ptSamplesPerPixel : 1;
        return picked;
    }
} // namespace Editor
