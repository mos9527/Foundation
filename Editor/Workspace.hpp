#pragma once
#include <RHIVulkan/Application.hpp>
#include <RenderCore/Presenter.hpp>
#include <SDL3/SDL.h>
#include "AssetLoad.hpp"
#include "Console.hpp"
#include "Document.hpp"
#include "HierarchySelection.hpp"
#include "HardwareStats.hpp"
#include "PlayInput.hpp"
#include "ProbePreview.hpp"
#include "SceneIcons.hpp"
#include "ScriptPackage.hpp"
#include "View.hpp"
#include <Renderer/Rasterizer/ProbeBake.hpp>
#include <Renderer/Rasterizer/LightmapBake.hpp>
namespace Editor
{
    enum FileEvent
    {
        openSceneEvent = 0x4645,
        appendSceneEvent,
        imagePathEvent,
        loadProbeEvent,
        saveProbeEvent,
        exportReflectionEvent,
        environmentPathEvent,
        importVolumeEvent,
        saveDocumentEvent,
        cookSceneEvent,
        openScriptEvent,
        projectImportEvent,
        projectFolderEvent,
        projectFolderFailedEvent
    };
    void RequestOpen(SDL_Window* window, FileEvent event = openSceneEvent, const char* directory = nullptr);
    enum class PropertiesTab
    {
        Render,
        Camera,
        Environment,
        Object,
        Material,
        Animation,
        Asset
    };
    struct ViewportOverlays
    {
        bool gizmos{true}, bones{}, showGrid{true}, showSceneStatistics{};
        bool showLights{true}, showCameras{true}, showVolumes{true}, showLightBVH{}, showScriptGizmos{true};
        bool showProbeBounds{}, showProbeSpheres{}, showProbeBricks{}, showProbeOccupancy{};
        int operation{};
    };
    struct Workspace : ViewportOverlays
    {
        ConsoleLog& console;
        SDL_Window* window{};
        UniquePtr<VulkanApplication> app;
        RHIApplicationScopedHandle<RHIDevice> device;
        UniquePtr<PipelineCache> pipelineCache;
        UniquePtr<JobSystem> jobs, importJobs, importWorkers;
        UniquePtr<JobSystem> libraryJobs;
        SharedPtr<ProjectLibrary> library;
        String selectedAsset, selectedPart;
        Array<char, 128> assetSearch{};
        ProjectLibrary::Listing shownAssets;
        struct AssetRow
        {
            size_t asset;
            ModelPart const* part;
        };
        Vector<AssetRow> filteredAssets{GLOBAL_ALLOC};
        Set<String> expandedAssets{GLOBAL_ALLOC};
        int assetFilter{};
        void DrawAssets();
        void AddModel(ProjectAsset const& asset, String const& localID, Optional<float3> placement = {});
        void CopyMaterial(ProjectAsset const& asset, String const& localID, uint64_t slot);
        void ViewportDropTarget(int index, ImVec2 origin, ImVec2 size);
        void FinishViewportDrop(CameraView& view);
        void DrawAssetProperties();
        bool choosingFolder{}, revealImport{};
        Vector<String> pendingImports{GLOBAL_ALLOC};
        void ChooseProjectFolder();
        void DrawProjectChooser();
        void OpenProject(char const* path, bool interactive = true);
        void ImportPath(char const* path);
        void ChooseAssets();
        void RequestAsset(char const* path, bool copy);
        RHIDeviceScopedHandle<RHISurface> surface;
        RHIDeviceScopedHandle<RHISwapchain> swapchain;
        Optional<bool> hdrPreference; // Follow the window until the user chooses an output.
        bool hdrAvailable{}, refreshDisplay{};
        bool vsync{false}, asyncCompute{false};
        RHISwapchainPresentMode vsyncOffMode{RHISwapchainPresentMode::Fifo};
        bool HDROutput() const { return swapchain->mDesc.colorSpace == RHIColorSpace::Hdr10St2084; }
        UniquePtr<Presenter> presenter;
        UniquePtr<Renderer> composite, prepare;
        UniquePtr<Scene> scene;
        Deque<UniquePtr<AssetLoad>> loads{GLOBAL_ALLOC};
        UniquePtr<AssetLoad> sphereDraft;
        UniquePtr<GPUSceneBuffers::Retirement> viewRetirement;
        struct GraphFeatures
        {
            bool dynamicMeshes{}, dynamicTextures{}, volumes{}, probes{}, normalizedReflections{};
            RHIAccelerationStructure* tlas{};
            uint32_t textures2D{}, textures3D{}, texturesCube{};
            bool operator==(GraphFeatures const&) const = default;
        } graphFeatures;
        uint64_t documentGeneration{};
        DocumentHistory history;
        ScriptHost scripts;
        ObjectPicker objectPicker;
        UniquePtr<ScriptPackage> anonymousConsole;
        struct Game
        {
            // Keep the resident Scene and its GPU handles stable for every viewport.
            // Restore its authoring data after the Lua VMs close, including on failed startup.
            struct SceneBinding
            {
                SceneData& active;
                SceneData authored;
                explicit SceneBinding(SceneData& scene) : active(scene), authored(std::exchange(scene, SceneData{})) {}
                ~SceneBinding() { active = std::move(authored); }
            } binding;
            PlaySession session;
            uint64_t publishedTick{};
            explicit Game(SceneData& scene) : binding(scene), session(scene) {}
            CameraView view;
            GameGizmoFrame gizmos;
            bool showGizmos{true};
            Map<int, CameraSettings> savedViews{GLOBAL_ALLOC};
            GPUScene::TextureStreamingSettings savedStreaming;
            ViewportOverlays savedOverlays;
            bool savedAutoSync{};
            Vector<PlayInput> keys{GLOBAL_ALLOC};
            bool foreground{}, focusOnOpen{}, stepRequested{};
        };
        UniquePtr<Game> game;
        UniquePtr<AudioWorld> audioPreview;
        bool previewVisible{}, previewPaused{};
        bool CanStartPlay() const;
        bool StartPlay();
        bool GameTab() const { return game && game->foreground; }
        void ShowGameTab(bool show);
        bool DrawPlayControls();
        void DrawGame(double elapsed, bool visible);
        void StopPlay();
        void SetPlayTransform(int node, Transform const& pivotPose, float3 parentOrigin);
        String consoleInput;
        Optional<PackageID> consolePackage;
        bool scriptGesture{};
        bool focusConsoleInput{};
        Vector<GizmoLine> scriptLines{GLOBAL_ALLOC};
        Optional<ScriptDistanceSlider> distanceDrag;
        uint32_t distanceDragID{};
        void LoadScript(String entry, PackageID id = PackageID::Project);
        bool CanRunScript() const;
        void RunScript(ScriptPackage& package, size_t command);
        void DrawConsole();
        void DrawConsoleScope(float height);
        void ApplyScriptResult(const ScriptContext& ctx, int root);
        void DrawScriptPanels();
        void DrawAttachments(uint64_t owner);
        void OpenScriptSource(ProjectAsset const& asset);
        int DrawScriptItems(const ScriptPackage& package, Span<const PanelItem> items);
        TimelinePlayers previewPlayers;
        uint64_t timelinePlayer{};
        bool timelinePinned{}, timelineChanged{true};
        void SyncTimeline();
        void FocusTimeline(uint64_t player);
        TimelineTransport PreviewTransport() const;
        void ApplyTransport(const TimelineTransport& transport);
        ScriptContext ScriptState();
        String documentPath, editLabel;
        SectionMask editFields{};
        bool suppressDrag{}, transformsOnly{};
        struct TransformStart
        {
            int index;
            uint64_t id;
            Transform rest, offsets;
            bool gizmo;
        };
        Vector<TransformStart> transformStarts{GLOBAL_ALLOC};
        ImVec2 gizmoPress{};
        void BeginTransform(int i, char const* label, bool gizmo = false);
        bool CanTransformGroup(bool scale) const;
        void TransformGroup(mat4 const& delta, char const* label, bool gizmo = false);
        void CheckLoadTargets(SceneData const& destination);
        void Edited(char const* label, SectionMask fields, bool trackedTransform = false);
        void EditValue(bool changed, char const* label, Section section);
        void FinishEdit();
        void CancelEdit();
        void FinishGesture();
        enum class DocumentCommand
        {
            Undo,
            Redo,
            Save,
            SaveAs,
            Cook
        };
        struct DocumentAction
        {
            DocumentCommand command;
            char const *name, *menu, *shortcut, *macShortcut;
            ImGuiKeyChord chord, alternate;
        };
        static constexpr Array<DocumentAction, 5> documentActions{{
            {DocumentCommand::Undo, "Undo", "Edit", "Ctrl+Z", "Cmd+Z", ImGuiMod_Ctrl | ImGuiKey_Z, 0},
            {DocumentCommand::Redo, "Redo", "Edit", "Ctrl+Shift+Z / Ctrl+Y", "Cmd+Shift+Z",
             ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z, ImGuiMod_Ctrl | ImGuiKey_Y},
            {DocumentCommand::Save, "Save", "File", "Ctrl+S", "Cmd+S", ImGuiMod_Ctrl | ImGuiKey_S, 0},
            {DocumentCommand::SaveAs, "Save As...", "File", "Ctrl+Shift+S", "Cmd+Shift+S",
             ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_S, 0},
            {DocumentCommand::Cook, "Cook Desktop Scene...", "File", nullptr, nullptr, 0, 0},
        }};
        String CommandLabel(DocumentCommand cmd) const;
        bool DocumentReady() const;
        void DrawDocumentMenu(StringView menu);
        void UpdateDocumentTitle();
        bool CanExecute(DocumentCommand cmd) const;
        void Execute(DocumentCommand cmd);
        void DocumentShortcuts();
        void SaveDocument(char const* path);
        void CookScene(char const* path);
        JobHandle cookJob;
        String cookError;
        void InstallDocument(SceneData&& data);
        void RestoreDocument(DocumentImage const& image, int direction, String label = {});
        void ResetDocument(char const* path = "");
        void SyncRenderSettings(bool force = false);
        void RestoreRenderSettings();
        Optional<Pipeline> launchPipeline;
        RenderSettings observedRenderSettings, renderScratch;
        size_t viewCheckpoint{};
        EnvironmentHandles environmentHandles{};
        bool environmentPreview{}, environmentFailed{};
        bool PrepareViewLighting();
        void AdvanceLoads();
        void DrawLoading();
        void PublishLoad(AssetLoad& load);
        void StartLoad(UniquePtr<AssetLoad> load);
        void ScheduleImports(bool frontSceneUnloaded = false);
        void UnloadScene();
        void CreateEmptyScene();
        void ConfigureViews(bool append);
        static constexpr int gameView = -2;
        int ActiveView() const { return GameTab() ? gameView : focused; }
        CameraView& View(int id) { return id == gameView ? game->view : views.at(id); }
        // Render graph passes retain pointers into their CameraView.
        Map<int, CameraView> views{GLOBAL_ALLOC};
        struct CameraPane
        {
            int view{1};
            UniquePtr<CameraPane> children[2];
            bool sideBySide{};
            float ratio{.5f};
            CameraPane* Find(int id, CameraPane*& parent);
        } panes;
        int nextView{2};
        SceneIconAtlas sceneIcons;
        bool autoSyncCameras{};
        Optional<CameraFraming> syncedFraming;
        bool settleHistory{};
        uint64_t blasLODRevision{};
        HierarchySelection selection;
        bool keepObjectRotation{};
        Vector<uint32_t> selectionMask{GLOBAL_ALLOC};
        struct ViewportStatistics
        {
            HardwareStats hardware;
            GSGeometryStats geometry, selected;
            GSMaterialStats materials;
            uint32_t selectedMaterials{}, selectedHair{}, selectedSubsurface{};
            Vector<uint8_t> materialSeen{GLOBAL_ALLOC}, geometrySeen{GLOBAL_ALLOC};
            void Update(GPUScene const& scene, Span<const uint32_t> mask);
            void Draw(ImDrawList* dl, ImVec2 origin, ImVec2 size, const CameraView& view) const;
        } statistics;
        int focused{1}, track{-1}, strip{-1}, clip{};
        float playhead{}, clipTime{};
        bool solo{}, playing{}, loop{true}, dirty{true}, running{true}, resize{};
        bool palette{};
        int selectedPass{-1}, activeMaterial{-1};
        bool resetLayout{};
        int graphTab{};
        bool graphResources{};
        int renderCamera{-1};
        bool tracePreviewRequested{};
        BakeMode bakeMode{BakeMode::APV};
        SharedPtr<LightmapPreview> lightmap;
        Vector<Pair<WeakPtr<const FLightmap>, SharedPtr<struct PreviewAtlas>>> lightmapAtlases{GLOBAL_ALLOC};
        Pair<SharedPtr<const FLightmap>, SharedPtr<const struct LightmapResult>> stagedLightmapData;
        SharedPtr<struct LightmapJob> lightmapJob;
        SharedPtr<struct LightmapInspector> lightmapInspector;
        SharedPtr<struct LightmapExportJob> lightmapExport;
        void ClearLightmap(bool dropCache = true);
        SharedPtr<const struct LightmapResult> LightmapData() const;
        void AdvanceLightmapExport();
        bool showLightmapper{}, lightmapOnly{}, focusBakeSettings{};
        float lightmapEV{};
        String lightmapStatus;
        bool BakeModeLocked() const;
        void SetBakeMode(BakeMode mode);
        void OpenBakeSettings();
        void DrawBakeMode();
        void DrawLightmapper();
        bool CanBakeLightmap() const;
        void RequestLightmap();
        void PublishLightmap();
        void AdvanceLightmap();
        void CheckLightmap();
        void CancelLightmap();
        UI::Progress LightmapProgress() const;
        bool showProbes{}, requestProbeBake{}, clearProbes{};
        uint64_t reflectionBakeTarget{}, reflectionExportTarget{};
        float3 reflectionBakeOrigin{};
        void AdvanceReflectionBake();
        void ExportReflectionHDR(char const* path);
        void AddReflectionProbe(int owner = -1);
        void DrawReflectionProbe(ScriptComponent& component);
        int probeBlockLevel{};
        float probeBlockOpacity{.15f};
        float probeDistance{30.f}, probeRadius{6.f}, probeSphereEV{};
        struct ProbeDrag
        {
            int view{-1}, face{};
            ImVec2 mouse{};
            float2 gradient{};
            float start{}, perspective{};
        } probeDrag;
        bool DrawProbeGizmos(int index, ImVec2 origin, ImVec2 size, bool hovered);
        void FitProbeGrid();
        UniquePtr<GPUScene> probeBakeScene;
        uint64_t probeBakeStamp{};
        ProbeBake probeBake{ProbeBake::Execution::Async};
        void CancelProbeBake();
        bool PrepareProbeScene();
        ProbePreview probePreview;
        bool retainProbeSurfaces{};
        int probeColor{};
        // Attach measurements to the actual bake, never to a reusable region index.
        Vector<Pair<SharedPtr<const FProbeVolume>, SharedPtr<const FProbeDebug>>> probeDiagnostics{GLOBAL_ALLOC};
        SharedPtr<const FProbeDebug> FindProbeDebug(const SharedPtr<const FProbeVolume>& field) const;
        ProbeRegion draftProbe;
        size_t selectedProbe{};
        SharedPtr<const FProbeVolume> publishedProbes;
        Optional<FProbeVolume> pendingProbes;
        Optional<SceneProbes> bakingProbes;
        SceneProbeLayout bakingLayout;
        uint64_t probeStatsHash{};
        ProbeBaseStats probeStats{};
        bool importingProbe{};
        ProbeRegion& SelectedProbe();
        void RecordProbeEdit(char const* label);
        void PublishProbes(ProbeVolumeHandle next);
        void DrawProbes();
        void DrawProbeToolbar(int index, bool compact);
        void DrawProbeStatus(int index);
        bool CanBakeProbes();
        void RequestProbeBake();
        void AdvanceProbes();
        UI::Progress ProbeProgress() const;
        void ProbeFile(const char* path, bool save);
        UniquePtr<CameraView> still;
        Optional<RenderedPixels> pendingSave;
        UI::ProgressTimer jobTimer;
        const char* completedTask{};
        uint64_t completedPaths{};
        WeakPtr<const FProbeDebug> completedProbeDebug;
        PropertiesTab propertiesTab{PropertiesTab::Render};
        int pinnedView{-1};
        bool timelineOpen{true}, focusTimeline{};
        Array<char, 96> propertySearch{};
        PhysicalLens const* editingLens{}; // Active DoF control in the current UI frame.
        ImVec2 relativeMotion{};
        ImGuiStyle baseStyle;
        float uiScale{};
        String error;
        Vector<int> hierarchyAncestors{GLOBAL_ALLOC};
        Vector<HierarchyRow> hierarchyRows{GLOBAL_ALLOC};
        Vector<uint32_t> hierarchyTypes{GLOBAL_ALLOC};
        bool Initialize(Optional<Pipeline> initialPipeline);
        void Swapchain();
        void Open(char const* path, FileEvent event = openSceneEvent);
        void RebakeVolume(SceneVolume& volume);
        int AddNode(String name, mat4 const* world = nullptr);
        void AddCamera();
        void AddProbeVolume(int owner = -1);
        void RemoveProbeVolume(size_t index);
        void DrawProbeComponent(int node);
        void AddLight(uint32_t type);
        void RequestPrimitive(PrimitiveType type);
        void Frame(float dt);
        void Draw(double elapsed);
        void Focus(int index);
        void SplitView();
        void SyncSplitCameras();
        void CloseView();
        bool PaneShown(CameraPane const& pane) const;
        void DrawPanes(CameraPane& pane, ImVec2 origin, ImVec2 size);
        void DrawStatus();
        void DrawViewport(int index);
        bool DrawNavigation(int index, ImVec2 origin, ImVec2 size);
        void DrawHierarchy();
        void DrawAddMenu();
        void DrawAddPopup();
        void DrawInspector();
        void CameraEdited(int camera, CameraView* orbit, bool lensOnly);
        void DrawMaterialPresets();
        void Inspect(PropertiesTab tab);
        void DrawGraph();
        void DrawAsyncComputeToggle(bool menu);
        void DrawTimeline();
        void DrawAnimationMount(PanelMount mount);
        PanelMount animationEdit{};
        int animationEditFrame{-1};
        void DrawPalette();
        void CancelPicks();
        void SelectNode(int node);
        void ApplyViewportPick(int node, PickMode mode);
        void InspectSelection(bool frame = false);
        void SetRowVisibility(HierarchyRow row, bool shown, bool recursive = false);
        void DrawSceneContextMenu(bool picking = false);
        void DeleteSelected();
        struct SunArc
        {
            int node{-1};
            ImVec2 center{};
            bool hdri{};
        };
        struct SunDrag
        {
            quat rotation{};
            float angle{};
            ImVec2 offset{};
        } sunDrag;
        bool DrawSunArc(CameraView& view, SunArc arc, bool hovered);
        int DrawSceneGizmos(CameraView& view, ImVec2 origin, ImVec2 size, bool hovered, SunArc& sun);
        void DrawMemory(CameraView& view);
        bool CanRenderImage(int view) const { return (view == gameView ? bool(game) : !game) && !still && !lightmapJob && !pendingSave; }
        bool CheckBakeMipBudget(const char* operation);
        void StartImageRender(int view);
        void EndImageRender(bool gpuComplete = false);
        bool DrawRenderProgress(int view);
        void ChooseRenderPath(const char* name, const char* title = "Save rendered image");
        void SaveImageRender(const char* path, int filter);
        void AdvanceImageRender();
        void FrameSelected(bool allViews = false);
        bool CanAlignSelectedToView() const;
        void AlignSelectedToView(bool keepRotation = false);
        void Shutdown();
    };
} // namespace Editor
