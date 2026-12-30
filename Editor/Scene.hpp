#pragma once
#include <Asset/Scene.hpp>
#include <Resource/Precompute.hpp>
#include <Renderer/Rasterizer/LightmapBake.hpp>
#include <Renderer/Rasterizer/ProbeBake.hpp>

namespace Editor
{
    using namespace Asset;
    enum class ScriptFieldType : uint8_t
    {
        Boolean,
        Number,
        String,
        Node,
        Light,
        Mesh,
        Clip
    };
    constexpr const char* scriptFieldTypes[] = {"boolean", "number", "string", "Node", "Light", "Mesh", "Clip"};
    struct ScriptField
    {
        String name;
        ScriptFieldType type{};
        bool boolean{};
        double number{};
        String text;
        uint64_t target{};
        mutable int targetIndex{-1}; // Lookup hint. Only the typed target ID is serialized.
    };
    struct ScriptModule
    {
        String path, source;
        // Only Modules/<identifier>/.../<identifier>.lua can become a project module.
        String Name() const;
    };
    struct TimelineSlot
    {
        // The original clip's document ID identifies a reusable slot across track edits.
        uint64_t source{}, target{};
    };
    struct TimelineSettings
    {
        uint64_t sequence{};
        bool autoplay{true}, loop{}, bindOwner{};
        float offset{}, speed{1};
        int priority{};
        Vector<TimelineSlot> slots{GLOBAL_ALLOC};
    };
    struct BoneBinding
    {
        uint64_t source{}, target{};
    };
    // Preorder binary tree. Each parameter node blends its next two subtrees in [0, 1].
    struct BlendNode
    {
        String parameter;
        float value{.5f};
        uint64_t clip{};
    };
    struct BoneWeight
    {
        uint64_t bone{};
        float weight{1};
        bool children{true};
    };
    struct AnimationLayer
    {
        String name;
        uint64_t clip{};
        float weight{1};
        bool additive{}, firstFrame{};
        Vector<BoneWeight> mask{GLOBAL_ALLOC};
    };
    struct IKSettings
    {
        String name;
        uint64_t joint{}, target{}, pole{};
        int axis{}; // 0 reaches with the two parent bones, 1..6 aim along +X,-X,+Y,-Y,+Z,-Z.
        float weight{1};
    };
    struct IKConstraint
    {
        String name;
        uint64_t owner{};
        int root{-1}, middle{-1}, tip{-1}, target{-1}, pole{-1};
        float3 axis{}, point{}, bend{};
        float weight{1};
        bool enabled{}, usePole{}, sampled{}, reachable{};
        float3 start{}, beforeMid{}, beforeEnd{}, afterMid{}, afterEnd{};
        Vector<int> affected{GLOBAL_ALLOC};
    };
    struct AnimatorSettings
    {
        Vector<BlendNode> tree{GLOBAL_ALLOC};
        Vector<AnimationLayer> layers{GLOBAL_ALLOC};
        Vector<IKSettings> constraints{GLOBAL_ALLOC};
    };
    struct ReflectionProbeSettings
    {
        float3 halfSize{2}, boxCenter{}, offset{}, bakedOrigin{};
        float blend{.5f};
        uint32_t normalization{1}, width{128}, samples{1024};
        Array<float, 9> referenceSH{};
        SharedPtr<const FTexture> capture;
        mat4 BoxWorld(mat4 const& pivotToWorld) const
        {
            return glm::scale(glm::translate(pivotToWorld, boxCenter), halfSize);
        }
        float3 Origin(mat4 const& pivotToWorld) const { return float3(pivotToWorld * float4(offset, 1)); }
        bool MatchesOrigin(mat4 const& pivotToWorld) const { return distance(Origin(pivotToWorld), bakedOrigin) <= .001f; }
        bool Valid() const;
    };

    struct ScriptComponent
    {
        uint64_t documentID{}, owner{};
        String type;
        Vector<ScriptField> fields{GLOBAL_ALLOC};
        String scriptAsset, scriptName, scriptSource;
        // Loose documents and cooked scenes carry the WAV instead of a project clip ID.
        String audioName;
        Vector<uint8_t> audioBytes{GLOBAL_ALLOC};
        TimelineSettings timeline;
        AnimatorSettings mixer;
        ReflectionProbeSettings reflection;
        Vector<BoneBinding> bones{GLOBAL_ALLOC}; // Armature overrides, including intermediate transforms.
        String armatureIssue; // Derived on document changes.
        int armatureAnimator{-1}; // Resolved from the bound root, including remapped skeletons.
    };
    ScriptComponent AnimatorComponent();
    inline constexpr char const* lightNames[] = {"Empty", "Directional", "Point", "Spot", "Disk", "Rect"};
    struct CookedGeometry
    {
        Vector<unsigned char> bytes{GLOBAL_ALLOC};
        AssetBytes backing;
        Span<const uint8_t> Payload() const { return backing ? backing.Bytes() : Span<const uint8_t>(bytes); }
        FBlobDeserializer BlobReader() const
        {
            return backing ? FBlobDeserializer(backing) : FBlobDeserializer(Span<const uint8_t>(bytes));
        }
        FSerializedMesh mesh;
        FSerializedCurve curve{};
    };
    struct Mesh
    {
        SharedPtr<const Asset::Mesh> source;
        int node{}, skin{-1}; // First referencing node for diagnostics, or the node driving deformation.
        GeometryHandle geometry{};
        bool initialUpload{true};
        uint64_t documentID{};
        bool Deformable() const { return skin >= 0 || (source && !source->targets.empty()); }
        bool PackDeformed(Vector<Skin> const& skins, Vector<Node> const& nodes);
        Vector<float> cachedWeights{GLOBAL_ALLOC};
        Vector<FVertex> morphed{GLOBAL_ALLOC};
        // Compiled per mesh so two meshes sharing a source skin can follow different rigs.
        bool detached{};
        Vector<int> boundJoints{GLOBAL_ALLOC};
        Vector<mat4> palette{GLOBAL_ALLOC};
        Vector<FDynamicVertex> packed{GLOBAL_ALLOC};
        SharedPtr<const CookedGeometry> cooked; // Held until the asynchronous upload completes.
        bool lightmapCooked{};
        String assetID, part, geometryRevision;
        FSerializedBounds Bounds(mat4 const& transform) const;
    };
    struct SceneMeshInstance
    {
        int node{}, material{};
        uint32_t mesh{};
        uint64_t motionID{};
        uint64_t documentID{};
        bool contributeGI{true};
    };
    struct SceneVolume
    {
        int node{};
        String source;
        Vector<String> grids{GLOBAL_ALLOC};
        int grid{}, maxResolution{256};
        String bakedGrid;
        SharedPtr<const FTexture> density;
        GSVolume medium;
        TextureHandle texture{};
        uint64_t documentID{};
        FSerializedBounds Bounds(mat4 const& world) const;
    };

    // Clip indices refer to this scene for the duration of one evaluation.
    struct ClipSample
    {
        int clip;
        float time, influence;
        enum class Mode
        {
            Base,
            Override,
            Additive,
            FromFirst
        } mode{Mode::Base};
        Span<const float> mask{}; // Compiled per clip channel. Empty means full coverage.
    };

    enum class ProbeSunSource : uint32_t { Auto, SceneNode, HDRI };
    enum class MainLightSource : uint32_t { Auto, SceneLight, HDRI };
    struct SceneProbes;
    struct ProbeBakePreset
    {
        const char* name;
        uint32_t gather, initialTraining;
        float targetRSE, absoluteTolerance;
        uint32_t requiredPercent;
        bool adaptiveStaticSampling;

        bool Matches(SceneProbes const& region) const;
        void Apply(SceneProbes& region) const;
    };

    namespace ProbePresets
    {
        inline constexpr ProbeBakePreset Open{"Open", 4096, 1024, .10f, 5e-5f, 99, true};
        inline constexpr ProbeBakePreset Balanced{"Balanced", 8192, 4096, .075f, 3.5e-5f, 99, false};
        inline constexpr ProbeBakePreset Exhaustive{"Exhaustive", 16384, 16384, .05f, 2.5e-5f, 100, false};
    }

    // Nodes specify placement only. Every visible box contributes to one bake.
    struct ProbeRegion
    {
        String name{"Scene"};
        int node{-1};
        FProbeGrid grid{};
        int minLevel{}, maxLevel{2};
        bool operator==(ProbeRegion const&) const = default;
    };

    struct SceneProbeLayout
    {
        Vector<ProbePlacement> regions{GLOBAL_ALLOC};
        FProbeGrid grid{};
        uint64_t hash{};
        int levels{};
    };

    struct SceneProbes
    {
        float spacing{2.f};
        uint32_t samples{ProbePresets::Balanced.gather}, trainingSamples{}, bounces{4}, maxProbes{32768};
        bool adaptiveGather{};
        ProbeGuide guide{ProbeBakeSettings::DefaultGuide};
        float targetGatherRSE{.01f};
        uint32_t maxGatherSamples{65536};
        bool adaptiveTraining{true}, stopAtCacheRSE{true}, perProbeRSE{true};
        uint32_t requiredConvergence{ProbePresets::Balanced.requiredPercent};
        uint32_t initialTrainingSamples{ProbePresets::Balanced.initialTraining}, maxCellSamples{};
        float targetCacheRSE{ProbePresets::Balanced.targetRSE};
        float absoluteTrainingTolerance{ProbePresets::Balanced.absoluteTolerance};
        bool visibility{true}, adaptiveSampling{ProbePresets::Balanced.adaptiveStaticSampling};
        bool precomputeRadianceTransfer{true}, surfaceCache{true};
        LightSampler lightSamplerMode{LightSampler::BVH};
        float sunHalfArc{};
        SharedPtr<const FProbeVolume> field;
        bool operator==(SceneProbes const&) const = default;
        void Adopt(FProbeVolume const& volume);
    };

    struct CameraSettings;
    // Only authored viewport fields, packed like history records. No frame state or GPU references.
    struct RenderSettings
    {
        void Capture(CameraSettings const& view, GPUScene::TextureStreamingSettings const& streaming);
        void Apply(CameraSettings& view, GPUScene::TextureStreamingSettings& streaming,
                   bool rayQueries = true, Optional<RendererKind> overridePipeline = {}) const;
        bool Empty() const { return values.empty(); }
        bool operator==(RenderSettings const&) const = default;

    private:
        Vector<uint8_t> values{GLOBAL_ALLOC};
    };

    struct SceneLightmap
    {
        bool enabled{};
        uint32_t size{1024}, samples{8192}, bounces{3};
        LightmapBakeSettings settings{.surfaceCache = true, .minSamples = 4096, .targetGatherRSE = .01f};
        bool adaptiveTraining{true}, adaptiveGather{true};
        uint64_t sceneHash{};
        SharedPtr<const FLightmap> field;

        bool Valid() const;
        void Adopt(FLightmap const& map);
        bool operator==(SceneLightmap const&) const = default;
    };

    struct SceneData : Asset::SceneContents
    {
        String assetFolder; // Relative to the project document. Empty for portable loose documents.
        String environmentAsset;
        Vector<ScriptModule> modules{GLOBAL_ALLOC}; // Embedded once per portable or cooked scene.
        RenderSettings renderSettings;
        Vector<ProbeRegion> probeRegions{GLOBAL_ALLOC};
        SceneProbes probes;
        String probeIssue;
        SceneLightmap lightmap;
        String lightmapIssue;
        int ProbeIndex(int node) const;
        void CreateProbeOwner(ProbeRegion& region);
        mat4 RestWorld(int node) const;
        FProbeGrid ProbeWorldGrid(ProbeRegion const& region) const;
        bool SetProbeWorldGrid(ProbeRegion& region, FProbeGrid grid) const;
        SceneProbeLayout ProbeLayout(ProbeRegion const* draft = nullptr) const;
        bool ProbeGridMatches() const;
        bool ProbeVisible(ProbeRegion const& region) const;
        String const& ProbeName(ProbeRegion const& region) const;
        uint64_t ProbeSourceHash(FProbeVolume const& volume) const;
        bool MatchesProbeSource(FProbeVolume const& volume) const;
        uint64_t LightmapSourceHash(FLightmap const& map) const;
        bool MatchesLightmapSource(FLightmap const& map, uint64_t sceneHash = 0) const;
        void DiscardStaleBakes();
        Vector<uint32_t> ProbeContributors() const;
        uint64_t BakeStamp(bool probes) const;
        void Schedule(float seconds, int soloClip, Vector<ClipSample>& samples) const;
        void SamplePose(Span<const ClipSample> samples, Span<const ClipSample> gameplay = {});
        // Each Animator owns a disjoint set of local transforms, including any non-joint intermediates.
        struct AnimatorPose
        {
            int root, node;
            Transform local;
            float3 weights;
            float shapeInfluence{};
        };
        Vector<AnimatorPose> animatorPose{GLOBAL_ALLOC};
        static constexpr int missingAnimator = -2;
        Vector<int> poseSlots{GLOBAL_ALLOC}; // Node to pose entry, -1 for scene transforms or missingAnimator.
        int AnimatorFor(int node) const;
        void ResolveAnimators();
        Vector<IKConstraint> constraints{GLOBAL_ALLOC}; // Play or preview instance, never serialized.
        const char* BindIK(uint64_t owner, const IKSettings& source, IKConstraint* out) const;
        void ResolveIK();
        void SolveIK(Span<const uint8_t> simulated = {});
        void MigrateAnimators();
        int ClipForRoot(uint64_t root, int source) const;
        int AnimatorClip(uint64_t owner, int source) const;
        // Pass owner zero while opening a document so missing asset references can be repaired.
        const char* MixerError(uint64_t owner, const AnimatorSettings& mixer) const;
        void CompileMask(int clip, Span<const BoneWeight> mask, Vector<float>& weights) const;
        void PropagateTransforms();
        // Native reference path, also used for initial poses on import workers.
        void Evaluate(float seconds, int soloClip = -1);
        bool AuditionOnOpen() const;
        float Duration(uint64_t sequence = 0) const;
        ScriptComponent const* Player(uint64_t id) const;
        int BoundClip(ScriptComponent const& player, int source) const;
        void MakeUnique(ScriptComponent& player, uint64_t sequence);
        void MigrateTimeline();
        void MigrateArmatures(bool placement = false);
        ScriptComponent DefaultArmature(uint64_t owner) const;
        bool BindArmature(ScriptComponent& component, uint64_t root, String& error) const;
        void ResolveArmatures();
        bool BakeTimelineSlots(String& error);
        void Adopt(Asset::FImportedScene&& imported);
        void ShareClipKeys();
        int PlaceAt(float3 point);
        void TakeWorld(SceneData& source);
        bool Append(SceneData&& incoming, int parent = -1);
        const char* ReparentError(int node, int parent, Transform* basis = nullptr) const;
        bool Reparent(int node, int parent);
        Vector<int> DeleteSubtrees(Span<const int> roots, Vector<GeometryHandle>& geometry,
                                   Vector<TextureHandle>& density);
        Vector<int> DeleteSubtree(int root, Vector<GeometryHandle>& geometry, Vector<TextureHandle>& density)
        {
            return DeleteSubtrees({&root, 1}, geometry, density);
        }
        float3 GeometryCenter(int node) const;
        Vector<Mesh> meshes{GLOBAL_ALLOC};
        Vector<SceneMeshInstance> instances{GLOBAL_ALLOC};
        uint64_t nextMotionID{};
        Vector<uint64_t> materialIDs{GLOBAL_ALLOC};
        Vector<SceneVolume> volumes{GLOBAL_ALLOC};
        Vector<int> instanceNodes{GLOBAL_ALLOC};
        Vector<ScriptComponent> components{GLOBAL_ALLOC};
        int sdrViewLUT{-1};
        bool useEnvironmentMap{true}, environmentUseShadow{true}, emissiveNEE{true};
        EnvironmentSunMode environmentSunMode{EnvironmentSunMode::Auto};
        float environmentSunThreshold{10.f}, environmentSunAngle{}; // Degrees, zero fits the source.
        ProbeSunSource probeSunSource{ProbeSunSource::Auto};
        uint64_t probeSunNodeID{};
        MainLightSource mainLightSource{MainLightSource::Auto};
        uint64_t mainLightID{}; // SceneLight document ID, independent of the APV sun node.
        uint32_t MainDirectional(bool hdriSun) const;
        bool IsProbeSun(SceneLight const& light) const;
        bool ProbeUsesHDRISun() const;
        FEnvironmentSunSettings SunSettings() const;
    };
    class Scene : public SceneData
    {
    public:
        Scene(RHIDevice* device, JobSystem* jobs);
        // Derived from the published environment products. Never serialized as an authored light.
        FEnvironmentSunSettings publishedSunSettings{};
        FEnvironmentSun environmentSun{};
        float environmentRadianceScale{1};
        float3 EnvironmentSunDirection() const;
        void Commit();
        UniquePtr<GPUScene> CreateBakeScene(bool probes) const;
        bool FreezeProbes(FProbeVolume& volume) const { return gpu->FreezeProbes(volume, bakeLights); }
        TextureHandle ReflectionTexture(ReflectionProbeSettings const& probe) const;
        uint32_t Required3DBindings() const;
        uint32_t RequiredCubeBindings() const;
        UniquePtr<GPUScene> gpu;
        // Only populated for lightmap contributors. A replacement source gets a new layout.
        struct LightmapMesh
        {
            SharedPtr<const Asset::Mesh> source;
            GeometryHandle geometry;
        };
        Map<WeakPtr<const Asset::Mesh>, LightmapMesh, std::owner_less<>> lightmapMeshes{GLOBAL_ALLOC};
        ProbeVolumeHandle probeHandle{};
        Map<int, TextureHandle> matcaps{GLOBAL_ALLOC};
        Map<StringView, TextureHandle> viewLUTs{GLOBAL_ALLOC};
        Vector<TextureHandle> textureHandles{GLOBAL_ALLOC};
        Vector<int> volumeNodes{GLOBAL_ALLOC}; // Same row order as the committed GPU volume table.
        uint32_t sceneIconTexture{};
        uint64_t revision{};

    private:
        Map<SharedPtr<const FTexture>, TextureHandle> reflectionTextures{GLOBAL_ALLOC};
        Vector<GSReflectionProbe> ReflectionRows();
        Vector<GSLight> bakeLights{GLOBAL_ALLOC};
    };
} // namespace Editor
