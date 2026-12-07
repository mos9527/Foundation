#pragma once
#include <Asset/Scene.hpp>
#include <span>
#include <Renderer/Renderer.hpp>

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
        std::vector<TimelineSlot> slots;
    };
    struct BoneBinding
    {
        uint64_t source{}, target{};
    };
    struct ScriptComponent
    {
        uint64_t documentID{}, owner{};
        String type;
        std::vector<ScriptField> fields;
        String scriptAsset, scriptName, scriptSource;
        TimelineSettings timeline;
        std::vector<BoneBinding> bones; // Armature overrides, including intermediate transforms.
        String armatureIssue; // Derived on document changes.
        int armatureAnimator{-1}; // Resolved from the bound root, including remapped skeletons.
    };
    ScriptComponent AnimatorComponent();
    inline constexpr char const* lightNames[] = {"Empty", "Directional", "Point", "Spot", "Disk", "Rect"};
    struct CookedGeometry
    {
        Vector<unsigned char> bytes{GLOBAL_ALLOC};
        FSerializedMesh mesh;
        FSerializedCurve curve{};
    };
    struct Mesh
    {
        SharedPtr<const Asset::Mesh> source;
        int node{}, skin{-1}; // First referencing node for diagnostics, or the node driving skinning.
        GeometryHandle geometry{};
        bool initialUpload{true};
        uint64_t documentID{};
        bool PackSkin(Skin const& binding, Vector<Node> const& nodes);
        // Compiled per mesh so two meshes sharing a source skin can follow different rigs.
        bool detached{};
        std::vector<int> boundJoints;
        Vector<mat4> palette{GLOBAL_ALLOC};
        Vector<FQVertex> packed{GLOBAL_ALLOC};
        SharedPtr<const CookedGeometry> cooked; // Held until the asynchronous upload completes.
        String assetID, part, geometryRevision;
        FSerializedBounds Bounds(mat4 const& transform) const;
    };
    struct SceneMeshInstance
    {
        int node{}, material{};
        uint32_t mesh{};
        uint64_t motionID{};
        uint64_t documentID{};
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
    };

    struct SceneData : Asset::SceneContents
    {
        String assetFolder; // Relative to the project document. Empty for portable loose documents.
        String environmentAsset;
        void Schedule(float seconds, int soloClip, std::vector<ClipSample>& samples) const;
        void SamplePose(std::span<const ClipSample> samples, std::span<const ClipSample> gameplay = {});
        // Each Animator owns a disjoint set of local transforms, including any non-joint intermediates.
        struct AnimatorPose
        {
            int root, node;
            Transform local;
            float3 weights;
        };
        std::vector<AnimatorPose> animatorPose;
        static constexpr int missingAnimator = -2;
        std::vector<int> poseSlots; // Node to pose entry, -1 for scene transforms or missingAnimator.
        int AnimatorFor(int node) const;
        void ResolveAnimators();
        void MigrateAnimators();
        int ClipForRoot(uint64_t root, int source) const;
        int AnimatorClip(uint64_t owner, int source) const;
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
        bool Append(SceneData&& incoming, int parent = -1);
        const char* ReparentError(int node, int parent, Transform* basis = nullptr) const;
        bool Reparent(int node, int parent);
        Vector<int> DeleteSubtrees(std::span<const int> roots, Vector<GeometryHandle>& geometry,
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
        std::vector<ScriptComponent> components;
        int sdrViewLUT{-1};
        bool useEnvironmentMap{true}, emissiveNEE{true};
    };
    class Scene : public SceneData
    {
    public:
        Scene(RHIDevice* device, JobSystem* jobs);
        void Commit();
        UniquePtr<GPUScene> gpu;
        Map<int, TextureHandle> matcaps{GLOBAL_ALLOC}, viewLUTs{GLOBAL_ALLOC};
        Vector<TextureHandle> textureHandles{GLOBAL_ALLOC};
        Vector<int> volumeNodes{GLOBAL_ALLOC}; // Same row order as the committed GPU volume table.
        uint32_t sceneIconTexture{};
        uint64_t revision{};

    private:
        bool supportsMeshShaders;
        bool UsesMeshlets(Mesh const& mesh) const { return supportsMeshShaders && mesh.skin < 0; }
    };
} // namespace Editor
