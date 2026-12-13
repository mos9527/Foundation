#pragma once
#include <Bindings/ImGui.hpp>
#include <Math/ModelViewProjection.hpp>
#include <Renderer/Postprocess.hpp>
#include <Renderer/Rasterizer/GTAO.hpp>
#include <Renderer/Rasterizer/TAA.hpp>
#include "Shaders/ViewParams.h"
#include "Tables/Matcaps.hpp"
#include "ViewLUTs.hpp"
#include "Scene.hpp"
#include "HierarchySelection.hpp"
#include "Progress.hpp"

struct FProbeDebug;

namespace Editor
{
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

    using Pipeline = RendererKind;
    enum class Display
    {
        Rendered,
        Normals,
        BaseColor,
        Position,
        TextureLOD,
        Diffuse,
        Specular,
        SampleCount,
        Meshlet,
        Overdraw,
        LightTiles,
        Matcap,
        SHARCGrid,
        SHARCOccupancy,
        SHARCRadiance,
        RTDirect,
        RTVisibility,
        MotionVectors,
        Count
    };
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
    struct ViewportResolution
    {
        const char* label;
        RHIExtent2D extent;
    };
    inline constexpr ViewportResolution viewportResolutions[] = {
        {"Preview", {}}, {"HD (1280 x 720)", {1280, 720}}, {"FHD (1920 x 1080)", {1920, 1080}},
        {"QHD (2560 x 1440)", {2560, 1440}}, {"UHD (3840 x 2160)", {3840, 2160}}};
    struct CameraFraming
    {
        float3 target{0, 1.35f, 0};
        quat rotation{quat(float3(-.18f, .38f, 0))};
        float distance{5.8f}, fov{60}, nearClip{.1f}, orthoHalfHeight{1};
        PhysicalLens lens{};
        int sceneCamera{-1}, lastSceneCamera{-1}, projection{};
        bool operator==(CameraFraming const&) const = default;
        Transform OrbitPose() const
        {
            return {.position = target + rotation * float3(0, 0, distance), .rotation = rotation};
        }
    };
    struct CameraSettings : CameraFraming
    {
        Pipeline pipeline{Pipeline::Raster};
        Display display{Display::Rendered};
        bool encodeDebugSrgb{true};
        Array<Display, 3> engineOutputs{};
        float moveSpeed{2};
        SceneCamera ResolveCamera(SceneData const& scene, Transform& pose) const;
        int EffectiveProjection(int requested) const;
        RHIExtent2D extent{};
        RendererConfig config{};
        RendererUBO ubo{};
        GTAOConfig gtao{};
        TAAConfig taa{};
        bool enableGTAO{true}, enableTAA{true}, enableFSR{FOUNDATION_WITH_FSR != 0};
        Postprocess::MotionBlurConfig motionBlur{};
        Postprocess::BloomConfig bloom{};
        Postprocess::CameraMeterConfig meter{};
        // Copied with the view settings so a still uses the look displayed at capture time.
        struct MeteredCamera
        {
            int camera{-2};
            Optional<float> exposure, focus;
        } metered;
        bool enableMotionBlur{}, enableBloom{}, bypassPost{};
        bool enableVignette{}, enableColorGrading{};
        float vignetteIntensity{.35f}, vignetteSmoothness{.65f};
        struct ColorGrading
        {
            float temperature{6500.f}, tint{}, saturation{1.f}, contrast{1.f};
            mat3 channelMixer{1.f};
        } grading;
        Postprocess::UberSettings DisplaySettings() const;
        int matcapIndex{kDefaultMatcap};
        float matcapBrightness{1.f};
        int sdrViewLUT{kDefaultViewLUTSdr}, hdrViewLUT{kDefaultViewLUTHdr};
        int sampleLimit{}, renderSamples{64}, renderSeconds{};
        bool paused{};
        int resolutionPreset{}, resolutionPercent{100}, pendingScale{100};
        int pendingShadowScale = int(config.rasterShadowScalePercent);
        int pendingProbeScale = int(config.rasterProbeScalePercent);
        int pendingGIScale = int(config.rasterGIScalePercent);
        int pendingFogScale = int(config.fogRenderScalePercent);
        float exposureOffset{};
        float adaptationHalfLife{.35f}, focusBias{};
        Optional<float> AutofocusDistance() const
        {
            if (!metered.focus)
                return {};
            return std::max(.001f, *metered.focus + focusBias);
        }
    };
    struct RenderedPixels
    {
        RHIExtent2D extent{};
        RHIDeviceScopedHandle<RHIBuffer> png, hdr;
    };

    struct CameraView : CameraSettings
    {
        String name;
        RHIExtent2D viewportExtent{1, 1};
        RHIExtent2D BaseExtent() const
        {
            return resolutionPreset == 0 ? viewportExtent : viewportResolutions[resolutionPreset].extent;
        }
        ViewportDrag drag{ViewportDrag::None};
        bool tracePaused{};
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
            bool capture{};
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
            std::vector<uint64_t> slots;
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
        bool visible{}, pickSubmitted{}, pickVolumeBounds{}, rebuild{true}, reset{true};
        bool builtPostDepthOfField{};
        uint64_t lastRevision{};
        uint64_t lastTextureResidencyRevision{};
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
        SharedPtr<const FProbeDebug> probeMetrics;
        uint32_t metricRow{}, metricBudget{};
        RHIDeviceScopedHandle<RHIBuffer> metricUpload;
        void AddProbeMetricPass(RendererOutputs& out, RendererResources const& resources);
        Vector<ProbeMarker> probeMarkers{GLOBAL_ALLOC};
        Vector<RHIDeviceScopedHandle<RHIBuffer>> probeUploads{GLOBAL_ALLOC};
        float probeRadius{};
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
        bool builtFSR{}, hdrOutput{}; // Still renders use the SDR transform for PNG readback.
        bool UsesFSR(Scene const& scene) const;
        void Destroy();
        void Build(RHIApplicationScopedHandle<RHIDevice> const& device, PipelineCache& cache, JobSystem* jobs,
                   Scene& scene, RHIExtent2D size, RHIExtent2D presentation = {});
        mat4 ProjectionMatrix(SceneCamera const& camera) const;
        void Matrices(SceneData const& scene, bool hasTLAS);
        int Render(Scene& scene, PhysicalLens const* editingLens = nullptr,
                   std::span<const uint32_t> selectionMask = {}, bool repeatPlayPose = false);
    };
    inline constexpr char const* pipelineNames[] = {"Rasterizer", "Progressive PT", "Realtime PT"};
    struct OutputInfo
    {
        const char* name;
        ViewFlags flag;
    };
    inline const OutputInfo outputs[] = {{"Rendered", 0u},
                                         {"Normals", ViewFlagsBits::Normal},
                                         {"Base color", ViewFlagsBits::BaseColor},
                                         {"World position", ViewFlagsBits::Position},
                                         {"Texture LOD", ViewFlagsBits::TextureLOD},
                                         {"Diffuse", ViewFlagsBits::AOVDiffuse},
                                         {"Specular", ViewFlagsBits::AOVSpecular},
                                         {"Sample count", ViewFlagsBits::AOVSampleCount},
                                         {"Meshlets", ViewFlagsBits::Meshlet},
                                         {"Overdraw", ViewFlagsBits::Overdraw},
                                         {"Light tiles", ViewFlagsBits::LightTiles},
                                         {"Matcap", 0u},
                                         {"SHARC grid", ViewFlagsBits::SHARCGrid},
                                         {"SHARC occupancy", ViewFlagsBits::SHARCOccupancy},
                                         {"SHARC radiance", ViewFlagsBits::SHARCRadiance},
                                         {"RT direct lighting", ViewFlagsBits::EnableRasterRTShadows},
                                         {"RT shadow visibility", ViewFlagsBits::EnableRasterRTShadows},
                                         {"Motion vectors", ViewFlagsBits::BaseColor}};
    static_assert(std::size(outputs) == size_t(Display::Count));
    bool ShadingRow(CameraView& view, bool engines, bool rayQueries, float reserveWidth = 0);
    bool PipelineCombo(CameraView& view, bool rayQueries);
    bool DisplayCombo(CameraView& view);
    void ResolutionCombo(CameraView& view);
    bool SceneCameraCombo(CameraView& view, SceneData const& scene);

    void SubmitEditorGraph(Renderer& graph);
} // namespace Editor
