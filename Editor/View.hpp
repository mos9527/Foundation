#pragma once
#include <Bindings/ImGui.hpp>
#include <Math/ModelViewProjection.hpp>
#include "CameraSettings.hpp"
#include "Shaders/ViewParams.h"
#include "HierarchySelection.hpp"
#include "Progress.hpp"

struct FProbeDebug;

namespace Editor
{
    enum class BakeMode { APV, Lightmap, Unlit };
    inline constexpr const char* bakeModeNames[] = {"APV", "Lightmap", "Unlit"};
    struct LightmapPreview;

    enum ProbeMetricView : int
    {
        ProbeSamples = 7, ProbeCacheReuse, ProbeGatherUncertainty, ProbeCacheUncertainty,
        ProbeSurfaceSamples, ProbeSurfaceUncertainty, ProbeSurfaceHits, ProbePilotRSE
    };
    constexpr bool IsProbeSurfaceMetric(int mode) { return mode >= ProbeSurfaceSamples && mode <= ProbeSurfaceHits; }
    const char* ProbeMetricUnavailable(int mode, const FProbeDebug* debug);
    inline constexpr const char* probeViewNames[] = {
        "Lit", "Bricks", "Validity", "Weights", "Irradiance", "Bake Only", "Specular Sky Visibility",
        "Samples", "Cache reuse", "Gather uncertainty", "Cache uncertainty",
        "Surface samples", "Surface uncertainty", "Surface hits", "Pilot probe RSE"};

    enum class ViewportDrag
    {
        None,
        PendingPick,
        PendingTogglePick,
        Orbit,
        PendingMenu,
        Fly,
        Pan
    };
    struct RenderedPixels
    {
        RHIExtent2D extent{};
        RHIDeviceScopedHandle<RHIBuffer> png, hdr;
    };

    struct CameraView : CameraSettings
    {
        String name;
        StringView lastLightingPreset{};
        RHIExtent2D viewportExtent{1, 1};
        RHIExtent2D BaseExtent() const
        {
            return resolutionPreset == 0 ? viewportExtent : viewportResolutions[resolutionPreset].extent;
        }
        ViewportDrag drag{ViewportDrag::None};
        bool tracePaused{};
        uint64_t lastTraceFrame{};
        UI::ProgressTimer traceTimer;
        bool AtSampleLimit() const { return sampleLimit > 0 && ubo.accumulatedFrames >= uint32_t(sampleLimit); }
        Optional<float3> orbitPivot;
        void FrameCamera(Transform const& pose);
        void SyncFraming(CameraFraming const& framing, bool cameraCut);
        void BindCamera(int camera);
        void BeginNavigation(SceneData const& scene);
        void SetOrbitSelection(SceneData const& scene, int node);
        void SetProjection(int next);
        void Orbit(ImVec2 delta, bool keepEye);
        void Pan(ImVec2 delta, float viewportHeight);
        void Zoom(float steps);
        struct GraphCanvas
        {
            static constexpr float nodeWidth = 180.f, nodeHeight = 44.f;
            Vector<ImVec2> positions{GLOBAL_ALLOC};
            size_t activeCount{}, edgeCount{};
            float width{}, height{};
            void Layout(Span<const Renderer::DebugGraphNode> nodes, Span<const Renderer::DebugGraphEdge> edges);
            bool fitPending{true};
            float zoom{1};
            ImVec2 pan{};
        } graphCanvas;
        struct ProfileLayout
        {
            struct Use
            {
                size_t ord;
                RHIResourceAccess access;
            };
            struct Track
            {
                Vector<Use> uses{GLOBAL_ALLOC};
                String sizeLabel;
                // Half-open interval in pass order, including any reserved history tail or head.
                size_t begin{}, end{};
                Vector<ResourceHandle> occupants{GLOBAL_ALLOC}; // Only populated on allocation owners.
            };
            Vector<PassHandle> order{GLOBAL_ALLOC};
            Vector<Track> tracks{GLOBAL_ALLOC}; // Indexed by logical resource handle.
            Vector<ResourceHandle> resources{GLOBAL_ALLOC}, sharedBlocks{GLOBAL_ALLOC};
            Vector<ResourceHandle> unshared{GLOBAL_ALLOC}, external{GLOBAL_ALLOC};
            PassHandle selectedPass{kInvalidHandle};
            ResourceHandle selectedResource{kInvalidHandle};
            bool hasCompute{};
            void Build(Renderer& graph, Span<const Renderer::DebugGraphNode> passes);
        } profileLayout;
        enum class ProfileMode { Lifetimes, Aliasing, Timing } profileMode{};
        ImGuiTextFilter resourceFilter;
        bool profileSharedOnly{};
        float profileZoom{1};
        struct PassTiming
        {
            float start{}, end{};
            Array<float, 256> history{};
        };
        Vector<PassTiming> profile{GLOBAL_ALLOC};
        int historyCount{}, historyIndex{};
        bool profilePaused{}, drawLightBVH{};
        float frameGPU{}, frameCPU{};
        struct StillImage
        {
            SceneCamera camera;
            Transform pose;
            RenderedPixels pixels;
            bool capture{}, offline{};
        };
        Optional<StillImage> stillImage;
        bool TracesPaths() const { return pipeline == Pipeline::Progressive || pipeline == Pipeline::Realtime; }
        bool Supports(Display mode) const;
        bool UsesPostDepthOfField(SceneData const& scene) const;
        bool AutoExposureActive() const { return meter.autoExposure && display == Display::Rendered && !bypassPost; }
        bool SupportsAutoFocus(SceneData const& scene) const;
        bool AutoFocusActive(SceneData const& scene) const;
        void UpdateCameraMeter(SceneData const& scene);
        void SetPipeline(Pipeline next);
        void SetDisplay(Display next);
        void DrawProfiler();
        UniquePtr<Renderer> graph;
        RHITextureScopedHandle<RHITextureView> imageView;
        ImTextureID image{};
        ResourceHandle readback{kInvalidHandle};
        ResourceHandle meterReadback{kInvalidHandle};
        Postprocess::CameraMeterConfig frameMeter{};
        Postprocess::CameraMeterReading meterReading{};
        double focusHoverStart{-1};
        int pickX{-1}, pickY{}, pressedGizmoNode{-1};
        PickMode pickMode{PickMode::Single};
        uint64_t pickerTicket{}, pressedPickerTicket{};
        struct AssetDrop
        {
            uint64_t document{};
            String asset, part;
            bool material{};
            float3 point{};
            // Capture the visible draw order at submission. A node can have several material slots.
            Vector<uint64_t> slots{GLOBAL_ALLOC};
            uint64_t slot{};
        };
        Optional<AssetDrop> assetDrop;
        void CancelPick()
        {
            assetDrop.reset();
            pickX = -1;
            pickSubmitted = false;
            pickMode = PickMode::Single;
            pickerTicket = 0;
        }
        Vector<RHIDeviceScopedHandle<RHIBuffer>> selectionUploads{GLOBAL_ALLOC};
        uint64_t selectionAddress{};
        uint32_t selectionWordCount{};
        bool shown{true}; // Workspace eye in the hierarchy. 'visible' records submission this frame.
        bool visible{}, pickSubmitted{}, pickVolumeBounds{}, pickLayers{}, rebuild{true}, reset{true};
        bool builtPostDepthOfField{};
        uint64_t lastRevision{};
        Vector<Renderer::DebugGraphNode> passes{GLOBAL_ALLOC};
        Vector<Renderer::DebugGraphEdge> edges{GLOBAL_ALLOC};
        String inspectedResource;
        Vector<int> pickNodes{GLOBAL_ALLOC};
        float4 outlineColor{}, gridColor{};
        void BindOverlay(PassHandle pass, Renderer* renderer, ResourceHandle target, const char* shaderPath) const;
        template <class T>
        void DrawGizmoQuads(PassHandle p, Renderer* g, RHICommandList* cmd, Vector<T> const& instances,
                            Vector<RHIDeviceScopedHandle<RHIBuffer>>& uploads)
        {
            // BeginExecute has waited for this slot, so other in-flight draws keep their buffer.
            auto& upload = uploads[g->GetSync()];
            size_t bytes = instances.size() * sizeof(T);
            if (!upload || upload->mDesc.size < bytes)
                upload = g->GetDevice()->CreateBuffer({.resource = {.heap = RHIDeviceHeapType::Upload,
                                                                    .hostAccess = RHIResourceHostAccess::WriteOnly,
                                                                    .coherent = true},
                                                       .usage = RHIBufferUsageBits::VertexBuffer,
                                                       .size = std::bit_ceil(bytes)});
            std::memcpy(upload->Map(), instances.data(), bytes);
            g->CmdBeginGraphics(p, cmd, displayExtent, {{{RHIAttachmentLoadOp::Load}}});
            cmd->SetViewport(0, 0, displayExtent.x, displayExtent.y, 0, 1, true)
                .SetScissor(0, 0, displayExtent.x, displayExtent.y)
                .BindVertexBuffer(0, {{upload.Get()}}, {{0}})
                .Draw(6, uint32_t(instances.size()));
            cmd->EndGraphics();
        }
        // One instanced quad per wire segment or icon. Only icons have an atlas rectangle.
        struct LightGizmo
        {
            float3 a, b;
            ImU32 color;
            float4 uv;
        };
        Vector<LightGizmo> lightGizmos{GLOBAL_ALLOC};
        Vector<RHIDeviceScopedHandle<RHIBuffer>> lightGizmoUploads{GLOBAL_ALLOC};
        float2 gizmoIconRadius{};
        float gizmoLineWidth{};
        void AddLightGizmoPass(ResourceHandle target, RendererOutputs const& out, ResourceHandle sampler,
                               Scene const& scene);
        struct ProbeMarker
        {
            float3 position;
            uint32_t index;
            float metric{-2};
        };
        BakeMode bakeMode{BakeMode::APV};
        SharedPtr<const LightmapPreview> lightmap, builtLightmap;
        float lightmapEV{};
        bool lightingOnly{};
        bool LightmapView() const
        {
            return bakeMode != BakeMode::APV && pipeline == Pipeline::Raster && display == Display::Rendered && !stillImage;
        }
        void BindLightmap(RendererConfig& cfg);
        SharedPtr<const FProbeDebug> probeMetrics;
        uint32_t metricRow{}, metricBudget{};
        RHIDeviceScopedHandle<RHIBuffer> metricUpload;
        void AddProbeMetricPass(RendererOutputs& out, RendererResources const& resources);
        Vector<ProbeMarker> probeMarkers{GLOBAL_ALLOC};
        Vector<RHIDeviceScopedHandle<RHIBuffer>> probeUploads{GLOBAL_ALLOC};
        // Per-view display adjustments stay out of camera settings, Play and still renders.
        float probeLitEV{}, probeIrradianceEV{}, probeBakeEV{};
        float probeRadius{}, probeSphereExposure{1.f};
        uint32_t probeRow{};
        void AddProbeGizmoPass(ResourceHandle target, RendererOutputs const& out, RendererResources const& resources);
        using FocusGuide = FocusGuidePush;
        FocusGuide focusGuide{};
        // Returns an eligible scene camera or -1 for this view's orbit lens.
        Optional<int> FocusGuideCamera(SceneData const& scene, int selectedNode,
                                            PhysicalLens const* editing = nullptr) const;
        void UpdateFocusGuide(SceneData const& scene, PhysicalLens const* editing);
        Vector<Renderer::MemoryStat> memory{GLOBAL_ALLOC};
        Vector<double> times{GLOBAL_ALLOC};
        RHIExtent2D displayExtent{};
        uint32_t builtRasterQueues{};
        bool builtRasterAdditive{};
        uint32_t debugQueues{kAllRasterQueues};
        uint32_t visibilityQueues{RasterQueueBit(RasterQueue::Opaque)};
        uint32_t& DebugQueues() { return display == Display::VisibilityBuffer ? visibilityQueues : debugQueues; }
        bool builtFSR{}, hdrOutput{}; // Still renders use the SDR transform for PNG readback.
        bool UsesFSR(Scene const& scene) const;
        void Destroy();
        void Build(RHIApplicationScopedHandle<RHIDevice> const& device, PipelineCache& cache, JobSystem* jobs,
                   Scene& scene, RHIExtent2D size, RHIExtent2D presentation = {});
        mat4 ProjectionMatrix(SceneCamera const& camera) const;
        void Matrices(SceneData const& scene, bool hasTLAS);
        int Render(Scene& scene, PhysicalLens const* editingLens = nullptr,
                   Span<const uint32_t> selectionMask = {}, bool repeatPlayPose = false);
    };
    inline constexpr char const* pipelineNames[] = {"Rasterizer", "Progressive PT", "Realtime PT"};
    struct OutputInfo
    {
        const char* name;
        ViewFlags flag;
        const char* hint{};
    };
    inline const OutputInfo outputs[] = {{"Rendered", 0u},
                                         {"Normals", ViewFlagsBits::Normal},
                                         {"Base color", ViewFlagsBits::BaseColor},
                                         {"World position", ViewFlagsBits::Position},
                                         {"Texture LOD", ViewFlagsBits::TextureLOD},
                                         {"Diffuse", ViewFlagsBits::AOVDiffuse},
                                         {"Specular", ViewFlagsBits::AOVSpecular},
                                         {"NEE-AT coverage", 0u, "Valid samples per tile. Black = 0, red = below threshold, blue to yellow = 1 to 8."},
                                         {"NEE-AT dominant light", 0u, "Color identifies the light with the largest combined weight. Black = no usable feedback."},
                                         {"NEE-AT concentration", 0u, "Dominant light's share of tile weight. Blue to yellow = 0 to 100%. Black = no usable feedback."},
                                         {"Meshlets", ViewFlagsBits::Meshlet},
                                         {"Overdraw", ViewFlagsBits::Overdraw},
                                         {"Light tiles", ViewFlagsBits::LightTiles},
                                         {"Matcap", 0u},
                                         {"SHARC grid", ViewFlagsBits::SHARCGrid},
                                         {"SHARC occupancy", ViewFlagsBits::SHARCOccupancy},
                                         {"SHARC radiance", ViewFlagsBits::SHARCRadiance},
                                         {"RT direct lighting", ViewFlagsBits::EnableRasterRTShadows},
                                         {"RT shadow visibility", ViewFlagsBits::EnableRasterRTShadows},
                                         {"Motion vectors", ViewFlagsBits::BaseColor},
                                         {"Visibility Buffer", ViewFlagsBits::VisibilityBuffer,
                                          "Inspect the winning triangle after depth and coverage tests."},
                                         {"Direct denoiser", ViewFlagsBits::EnableRasterRTShadows,
                                          "Inspect native direct reconstruction without changing the Rendered output."}};
    static_assert(std::size(outputs) == size_t(Display::Count));
    inline constexpr struct { const char* name; const char* hint; } visibilityViews[] = {
        {"Triangle ID", "One color per triangle and instance, independent of draw order."},
        {"Instance ID", "One color per pickable instance. Black is background."},
        {"Barycentrics", "Red, green and blue show the perspective-correct weights of the three corners."},
        {"Facing", "Teal marks front faces, orange marks back faces. Culled faces are absent."},
        {"Reactive Mask", "Brighter pixels have a stronger two-bit reactive mask after coverage testing."},
        {"Surface Program", "Blue is Standard, orange is Unlit. Shows the program that resolved each pixel."},
        {"Resolve Writes", "Green = one write. Red = missing, magenta = unexpected or duplicate, black = background."},
    };
    bool VisibilityMenu(CameraView& view);
    // Same channel order as ECSDirectDebug. The first four views show both lighting streams.
    inline constexpr struct { const char* name; const char* hint; } directViews[] = {
        {"Reconstructed", "Full-resolution direct lighting after reconstruction and material response."},
        {"Diffuse", "Reconstructed diffuse direct radiance at the receiver."},
        {"Specular", "Reconstructed specular direct radiance at the receiver."},
        {"Raw", "Unfiltered direct radiance, including sparse sampling compensation."},
        {"Temporal", "Selected stream before spatial filtering and upsampling."},
        {"Sample status", "Green = observed, including black. Blue = history retained. Red = missing. Magenta = receiver mismatch."},
        {"Coverage gaps", "Missing or partial coverage after spatial filtering and upsampling. Red = diffuse, cyan = specular."},
        {"Sampling confidence", "Prior from the selected local light probability, visibility and guide support. Black on skipped phases."},
        {"Observed confidence", "Squared mean over mean square of raw luminance. Red = diffuse, cyan = specular."},
        {"Shading confidence", "Confidence used to adjust temporal and spatial filtering. Red = diffuse, cyan = specular."},
        {"History confidence", "Reprojected history agreement with the current neighborhood. Red = diffuse, cyan = specular."},
        {"History length", "Valid observations since history reset, from black to white at 32 samples."},
        {"Relative noise", "Standard deviation over mean luminance. Red = diffuse, cyan = specular. White at 100% for both."},
        {"History rejection", "Green = accepted, gray = reset, violet = motion, blue = offscreen, magenta = ID, red = depth, orange = normal, yellow = roughness, black = no history."},
        {"Luminance variance", "Logarithmic variance of raw direct lighting. Red = diffuse, cyan = specular. White at 255 for both."},
    };
    bool DirectMenu(CameraView& view);
    bool ShadingRow(CameraView& view, bool engines, RHIDeviceCapabilities const& caps, float reserveWidth = 0);
    bool DebugQueueFilter(CameraView& view, bool toolbar);
    bool PipelineCombo(CameraView& view, RHIDeviceCapabilities const& caps);
    bool DisplayCombo(CameraView& view);
    void ResolutionCombo(CameraView& view);
    bool SceneCameraCombo(CameraView& view, SceneData const& scene);

    UniquePtr<Renderer> BuildScenePreparation(RHIApplicationScopedHandle<RHIDevice> const& device, PipelineCache& cache,
                                             JobSystem* jobs, GPUScene& gpu);
    void SubmitEditorGraph(Renderer& graph);
} // namespace Editor
