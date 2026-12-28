#define SDL_MAIN_HANDLED
#define FOUNDATION_EXAMPLES_IMPLEMENTATION
#include "GltfViewer.hpp"
#include <Asset/Importer/Texture.hpp>
#include <Bindings/ImGui.hpp>
#include <Editor/DisplayPass.hpp>
#include <Renderer/FSR.hpp>
#include <Renderer/ProgressivePathtracer.hpp>
#include <Renderer/RealtimePathtracer.hpp>

using Editor::Display;
using enum RendererKind;

void GltfViewer::Build(Renderer* r, GPUScene& gpu)
{
    // Load only the selected preset. GPUScene owns the cached texture across graph rebuilds.
    const bool useMatcap = display == Display::Matcap;
    auto& texture = useMatcap ? matcaps[matcap] : luts[lut];
    if (!texture.IsValid())
    {
        FTexture source(GLOBAL_ALLOC);
        if (useMatcap)
            LoadRGBA8(source, r->GetApplication()->ResolveRelativePathBase(kMatcaps[matcap].path));
        else
            LoadDDS(source, r->GetApplication()->ResolveRelativePathBase(kViewLUTsSdr[lut].path));
        const char* label = useMatcap ? kMatcaps[matcap].label : kViewLUTsSdr[lut].label;
        CHECK(gpu.Upload(source, texture, label, true) == GPUScene::Result::Ready);
    }

    auto cfg = config;
    if (pipeline != Raster || display != Display::Rendered)
        cfg.probeDebug = 0;
    if (pipeline == Raster && (display != Display::Rendered || cfg.probeDebug))
        cfg.rasterDebugQueues = display == Display::VisibilityBuffer ? visibilityQueues : debugQueues;
    const bool rendered = display == Display::Rendered && !cfg.probeDebug;
    builtFSR = FOUNDATION_WITH_FSR && enableFSR && pipeline != Progressive && rendered && !bypassPost &&
               projection == uint32_t(CameraProjection::Perspective);
    cfg.temporalReconstruction = builtFSR;
    Editor::ConfigureDisplay(cfg, ubo, pipeline, display, directChannel, tracePaused);

    auto res = CreateGPUSceneRendererResources(r, &gpu);
    BuildGPUSceneUpdatePass(r, res);
    RendererOutputs out{};
    ResourceHandle sceneColor = kInvalidHandle;
    const bool postDOF = depthOfField && Postprocess::DepthOfFieldFeature().SupportsRenderer(pipeline);
    if (pipeline == Raster)
    {
        RasterFeature features[2];
        size_t count = 0;
        if (enableGTAO && Editor::UsesLighting(display))
            features[count++] = GTAOFeature(&gtao);
        if (enableTAA && rendered && !builtFSR)
            features[count++] = TAAFeature(&taa);
        const bool composed = (builtFSR || (rendered && postDOF)) && !enableMotionBlur;
        BuildRasterRenderGraph(r, &ubo, res, cfg, out, {features, count}, composed ? &sceneColor : nullptr);
    }
    else if (pipeline == Realtime)
        BuildRealtimePathTracerRenderGraph(r, &ubo, res, cfg, out);
    else
        BuildProgressivePathTracerRenderGraph(r, &ubo, res, cfg, out);
    if (display == Display::MotionVectors)
        out.motionVectors = BuildGeometryMotionVectors(r, res, out);

    auto filtered = out;
    Postprocess::FeatureContext stack{r, res, filtered, sceneColor};
    if (Editor::UsesLighting(display) && out.debugOutput == kInvalidHandle)
    {
        Postprocess::Feature features[4];
        size_t count = 0;
        if (enableMotionBlur && pipeline != Progressive)
            features[count++] = Postprocess::MotionBlurFeature(&motionBlur);
        if (postDOF)
            features[count++] = Postprocess::DepthOfFieldFeature();
        if (enableBloom)
            features[count++] = Postprocess::BloomFeature(&bloom);
#if FOUNDATION_WITH_FSR
        Postprocess::FSRConfig fsr{&ubo, r->GetSwapchainExtent(), &motionBlur.frameSeconds};
        if (builtFSR)
            features[count++] = Postprocess::FSRFeature(&fsr);
#endif
        Postprocess::BuildStack(stack, {features, count});
    }
    using Address = RHIDeviceSampler::SamplerDesc::AddressMode;
    auto sampler = r->CreateSampler({.addressMode = {Address::ClampToEdge, Address::ClampToEdge, Address::ClampToEdge}});
    Editor::AddDisplayPass(stack, out, display, lastTraceFrame, sampler, cfg.probeDebug && out.debugOutput != kInvalidHandle,
        [this, index = texture.index](uint32_t source, bool hasBloom)
        {
            auto settings = bypassPost ? Postprocess::UberSettings{} : look;
            settings.Exposure = ubo.camEV;
            if (!bypassPost)
            {
                const auto rows = transpose(channelMixer * Postprocess::WhiteBalanceMatrix(temperature, tint));
                settings.red = rows[0];
                settings.green = rows[1];
                settings.blue = rows[2];
            }
            return Editor::DisplayPush{{}, grid ? gridColor : float4(0), 0, uint32_t(Editor::outputs[int(display)].flag),
                                       index, encodeDebugSrgb, bypassPost && source < EDITOR_MOTION ? 0u : source,
                                       !bypassPost && hasBloom ? bloom.intensity : 0.f, settings, matcapBrightness};
        });
}

void GltfViewer::Update(Renderer* r, GPUScene& gpu, FExampleOrbitCamera const& camera)
{
    (void)gpu.Poll(0);
    auto revision = gpu.StaticMeshLODRevision();
    if (revision != blasLODRevision)
    {
        blasLODRevision = revision;
        ubo.accumulatedFrames = 0;
        ++ubo.ptDenoiseHistoryEpoch;
    }
    const int mip = pipeline == Raster ? -1 : gpu.textureStreaming.PathTracingMip();
    const bool ready = gpu.BeginTextureFrame(mip >= 0, &textureError);
    gpu.UpdateUBO(ubo);
    if (mip != ubo.ptMaterialMip || (!ready && textureError.empty()))
    {
        ubo.accumulatedFrames = 0;
        ++ubo.ptDenoiseHistoryEpoch;
    }
    ubo.ptMaterialMip = mip;
    motionBlur.frameSeconds = ImGui::GetIO().DeltaTime;
    ubo.aperture = depthOfField ? aperture : 0;
    ubo.ptPrimaryLightVisibility = config.ptPrimaryLightVisibility;
    tracePaused = pipeline == Progressive && ubo.accumulatedFrames &&
                  (paused || (sampleLimit && ubo.accumulatedFrames >= sampleLimit));
    if (!tracePaused)
        lastTraceFrame = r->GetFrame();
    ubo.ptSamplesPerPixel = pipeline == Progressive ? samplesPerFrame : 1;
    if (pipeline == Progressive && sampleLimit > ubo.accumulatedFrames)
        ubo.ptSamplesPerPixel = std::min(samplesPerFrame, sampleLimit - ubo.accumulatedFrames);

    const auto extent = config.renderExtent;
    float2 jitter{};
#if FOUNDATION_WITH_FSR
    if (builtFSR)
        jitter = Postprocess::FSRJitter(r->GetFrame(), extent.x, r->GetSwapchainExtent().x) *
                 float2(2.f / extent.x, -2.f / extent.y);
    else
#endif
    if (enableTAA && pipeline == Raster && display == Display::Rendered && !config.probeDebug)
        jitter = Editor::RasterJitter(ubo.accumulatedFrames, extent, taa, config, gpu.GetTLAS() != nullptr);
    auto proj = camera.proj;
    if (projection == uint32_t(CameraProjection::Orthographic))
    {
        const float h = camera.radius * std::tan(.5f * camera.fovY);
        const float w = h * camera.aspect;
        proj = glm::orthoRH_ZO(-w, w, -h, h, std::max(1000.f, camera.radius * 64), camera.zNear);
    }
    UpdateRendererCameraUBO(ubo, r->GetFrame(), camera.view, proj, jitter);
    ubo.cameraProjection = projection;
    ubo.camPosition = float4(camera.position, 0);
    ubo.camDirection = float4(camera.rot * float3(0, 0, -1), 0);
    ubo.projPlanes = planeSymmetric(proj);
    ubo.zNear = camera.zNear;
    if (pipeline != Raster)
        ubo.dbgViewFlags = Editor::outputs[int(display)].flag;
}

void GltfViewer::FrameSubmitted()
{
    if (!tracePaused)
        ubo.accumulatedFrames += ubo.ptSamplesPerPixel;
}
