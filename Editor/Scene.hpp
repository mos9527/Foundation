#pragma once
#include <Renderer/Mesh.hpp>
#include <Renderer/Renderer.hpp>

namespace Editor
{
    struct Transform
    {
        float3 position{0};
        quat rotation{0, 0, 0, 1};
        float3 scale{1};
        mat4 Matrix() const;
        static Transform FromMatrix(mat4 const& value);
    };
    struct Node
    {
        String name;
        int parent{-1};
        Transform rest{}, pose{};
        mat4 world{1};
        // Pivot in the original local coordinates shared by geometry, children, and animation.
        float3 origin{0};
        float3 animationTranslationOffset{0};
        quat animationRotationOffset{0, 0, 0, 1};
        bool joint{};
        bool visible{true};
        mat4 OriginWorld() const { return glm::translate(world, origin); }
        Transform RestAtOrigin(float3 parentOrigin) const;
        void SetRestAtOrigin(Transform transform, float3 parentOrigin);
        void AlignPose(Transform const& local);
    };
    struct Skin
    {
        Vector<int> joints{GLOBAL_ALLOC};
        Vector<mat4> inverseBind{GLOBAL_ALLOC};
    };
    struct Curve
    {
        Vector<FCurveLeaf> leaves{GLOBAL_ALLOC};
        FSerializedBounds bounds{FSerializedBounds::Empty()};
        bool Upload(GPUScene& gpu, GeometryHandle& geometry) const;
    };
    struct Mesh
    {
        int node{}, material{}, skin{-1};
        GeometryHandle geometry{};
        Vector<FVertex> vertices{GLOBAL_ALLOC};
        Vector<uint32_t> indices{GLOBAL_ALLOC};
        Vector<glm::uvec4> joints{GLOBAL_ALLOC};
        Vector<float4> weights{GLOBAL_ALLOC};
        Vector<mat4> palette{GLOBAL_ALLOC};
        Vector<FQVertex> packed{GLOBAL_ALLOC};
        SharedPtr<const Curve> curve;
        FSerializedBounds Bounds(mat4 const& transform) const;
    };
    enum class ChannelPath
    {
        Translation,
        Rotation,
        Scale
    };
    enum class Interpolation
    {
        Step,
        Linear,
        Cubic
    };
    struct Channel
    {
        int node{};
        ChannelPath path{};
        Interpolation interpolation{};
        Vector<float> times{GLOBAL_ALLOC};
        Vector<float4> values{GLOBAL_ALLOC};
    };
    struct Clip
    {
        String name;
        Vector<Channel> channels{GLOBAL_ALLOC};
        float start{}, end{};
    };
    struct Strip
    {
        int clip{};
        float start{}, end{}, clipStart{}, clipEnd{}, rate{1}, influence{1};
        bool cyclic{};
    };
    struct Track
    {
        String name;
        bool mute{};
        Vector<Strip> strips{GLOBAL_ALLOC};
    };
    struct PhysicalLens
    {
        bool dof{};
        float sensor{36}, fstop{2.8f}, focus{10};
        uint32_t blades{};
        float bladeRotation{}, apertureRatio{1};
        bool operator==(PhysicalLens const&) const = default;
    };
    struct SceneCamera
    {
        int node;
        float fov, nearClip;
        PhysicalLens lens{};
        int projection{};
        float2 orthoHalfSize{};
        float farClip{};
        float OrthoHalfHeight(float aspect) const { return std::max(orthoHalfSize.y, orthoHalfSize.x / aspect); }
    };
    inline constexpr char const* lightNames[] = {"Empty", "Directional", "Point", "Spot", "Disk", "Rect"};
    struct SceneLight
    {
        int node;
        GSLight light;
        bool normalizePower{true};
        void SetType(uint32_t type);
    };

    struct SceneTexture
    {
        SharedPtr<const FTexture> image;
        bool opaqueAlpha{};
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
        bool Bake(String& error);
        FSerializedBounds Bounds(mat4 const& world) const;
    };

    struct SceneData
    {
        bool Load(char const* path, String& error);
        bool LoadVolume(char const* path, String& error);
        void Append(SceneData&& incoming);
        Vector<int> DeleteSubtree(int root);
        float3 GeometryCenter(int node) const;
        Vector<SceneTexture> textures{GLOBAL_ALLOC};
        SharedPtr<FTexture> environmentMap;
        bool useEnvironmentMap{true};
        bool emissiveNEE{true};
        String name;
        Vector<Node> nodes{GLOBAL_ALLOC};
        Vector<int> order{GLOBAL_ALLOC};
        Vector<Mesh> meshes{GLOBAL_ALLOC};
        Vector<SceneVolume> volumes{GLOBAL_ALLOC};
        Vector<Skin> skins{GLOBAL_ALLOC};
        Vector<String> materialNames{GLOBAL_ALLOC};
        Vector<GSMaterial> materials{GLOBAL_ALLOC};
        Vector<Clip> clips{GLOBAL_ALLOC};
        Vector<Track> tracks{GLOBAL_ALLOC};
        Vector<SceneCamera> cameras{GLOBAL_ALLOC};
        Vector<SceneLight> lights{GLOBAL_ALLOC};
        Vector<int> instanceNodes{GLOBAL_ALLOC};
        float3 environment{0.32f, 0.38f, 0.45f};
        float3 environmentTint{1};
        float environmentPower{1}, environmentAzimuth{};
        float exposure{};
        int sdrViewLUT{-1};
    };
    class Scene : public SceneData
    {
    public:
        Scene(RHIDevice* device, JobSystem* jobs);
        bool Upload(String& error, float time = 0, int soloClip = -1);
        bool LoadEnvironmentMap(char const* path, String& error);
        void Evaluate(float seconds, int soloClip = -1);
        void Commit(bool initial);
        float Duration() const;
        int FirstInstance(int node) const;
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
