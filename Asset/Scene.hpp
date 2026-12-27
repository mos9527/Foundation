#pragma once
#include <optional>
#include <Resource/Curve.hpp>
#include <Resource/Material.hpp>
#include <Resource/Mesh.hpp>
#include <Resource/SceneFlags.h>

namespace Asset
{
    struct Transform
    {
        float3 position{0};
        quat rotation{0, 0, 0, 1};
        float3 scale{1};
        mat4 Matrix() const;
        static Transform FromMatrix(mat4 const& value);
    };
    struct ShapeKey
    {
        String name;
        float initial{}, weight{}, pose{}; // Imported default, authored value and sampled animation.
        std::optional<float> overrideWeight; // Play only, survives animation sampling until released.
        float Value() const { return overrideWeight.value_or(pose); }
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
        float3 animationScaleFactor{1};
        bool joint{};
        bool visible{true};
        uint64_t documentID{};
        String tag; // Optional authored role, independent of the editable display name.
        // All nodes of a placement share the document ID of its anchor, including sibling roots.
        String assetID, sourceName, sourceKey;
        uint64_t instanceRoot{};
        Vector<ShapeKey> shapeKeys{GLOBAL_ALLOC};
        mat4 OriginWorld() const { return glm::translate(world, origin); }
        Transform AtOrigin(Transform local, float3 parentOrigin) const;
        Transform FromOrigin(Transform pivot, float3 parentOrigin) const;
        Transform RestAtOrigin(float3 parentOrigin) const { return AtOrigin(rest, parentOrigin); }
        void SetRestAtOrigin(Transform transform, float3 parentOrigin);
        void AlignPose(Transform const& local);
    };
    struct Skin
    {
        Vector<int> joints{GLOBAL_ALLOC};
        Vector<mat4> inverseBind{GLOBAL_ALLOC};
        int root{-1}; // Source hierarchy anchor. Joint and inverse-bind order never change on rebinding.
        uint64_t documentID{};
        int animatorRoot{-1}; // Imported rig owner, retained when its Animator is explicitly removed.
    };
    struct Curve
    {
        AssetArray<FCurveLeaf> leaves{GLOBAL_ALLOC};
        FSerializedBounds bounds{FSerializedBounds::Empty()};
    };
    struct MorphTarget
    {
        AssetArray<float3> positions{GLOBAL_ALLOC}, normals{GLOBAL_ALLOC}, tangents{GLOBAL_ALLOC};
    };
    struct Mesh
    {
        AssetArray<FVertex> vertices{GLOBAL_ALLOC};
        AssetArray<uint32_t> indices{GLOBAL_ALLOC};
        // UV1 shares vertex IDs with UV0. A generated layout is already optimized and split along seams.
        AssetArray<float2> lightmapUV{GLOBAL_ALLOC};
        AssetArray<uint32_t> lightmapCharts{GLOBAL_ALLOC}; // Mesh-local chart ID per LOD0 triangle.
        float lightmapAspect{1}; // Preserve chart proportions when placing the normalized rectangle.
        AssetArray<glm::uvec4> joints{GLOBAL_ALLOC};
        AssetArray<float4> weights{GLOBAL_ALLOC};
        SharedPtr<const Curve> curve;
        String importPart;
        Vector<MorphTarget> targets{GLOBAL_ALLOC};
    };
    enum class ChannelPath
    {
        Translation,
        Rotation,
        Scale,
        Weights
    };
    enum class Interpolation
    {
        Step,
        Linear,
        Cubic
    };
    struct ChannelKeys
    {
        Vector<float> times{GLOBAL_ALLOC};
        // Weight samples span ceil(target count / 4) float4s, including cubic tangents.
        Vector<float4> values{GLOBAL_ALLOC};
    };
    struct Channel
    {
        int node{};
        ChannelPath path{};
        Interpolation interpolation{};
        SharedPtr<const ChannelKeys> keys;
        uint64_t documentID{};
    };
    struct Clip
    {
        String name;
        Vector<Channel> channels{GLOBAL_ALLOC};
        float start{}, end{};
        uint64_t documentID{};
        String assetID, part;
        uint64_t targetRoot{};
        String issue; // Unresolved bindings retain their ID and strips, but cannot contribute a pose.
        bool filtered{};
    };
    struct Strip
    {
        int clip{};
        float start{}, end{}, clipStart{}, clipEnd{}, rate{1}, influence{1};
        bool cyclic{};
        uint64_t documentID{};
    };
    struct TrackData
    {
        struct Parameter
        {
            String name;
            float value{};
        };
        struct Binding
        {
            uint64_t player{}, target{};
        };
        struct Marker
        {
            String name;
            float time{};
        };

        String type;
        float start{}, end{};
        Vector<Parameter> parameters{GLOBAL_ALLOC};
        Vector<Binding> bindings{GLOBAL_ALLOC};
        Vector<Marker> markers{GLOBAL_ALLOC};
        uint64_t Target(uint64_t player) const
        {
            for (auto& b : bindings)
                if (b.player == player)
                    return b.target;
            return 0;
        }
    };
    struct Track
    {
        String name;
        bool mute{};
        Vector<Strip> strips{GLOBAL_ALLOC};
        uint64_t documentID{}, sequence{};
        TrackData data;
        float Duration() const
        {
            float duration = data.end;
            for (auto& marker : data.markers)
                duration = std::max(duration, marker.time);
            for (auto& strip : strips)
                duration = std::max(duration, strip.end);
            return duration;
        }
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
        uint64_t documentID{};
        float OrthoHalfHeight(float aspect) const { return std::max(orthoHalfSize.y, orthoHalfSize.x / aspect); }
    };
    struct SceneLight
    {
        int node;
        GSLight light{.flags = to_integer(GSLightFlagsBits::UseShadow)};
        bool normalizePower{true};
        uint64_t documentID{};
        float intensityScale{1.f};
        float sampledPower{-1.f}; // Transient Timeline override, never serialized.
        bool contributeGI{true};
        float EffectivePower() const;
        void SetType(uint32_t type);
    };

    struct SceneTexture
    {
        SharedPtr<const FTexture> image;
        bool opaqueAlpha{};
        String name;
        uint64_t documentID{};
        String sourceURI; // External glTF image path, relative to the model. Empty for embedded images.
        String assetID, sourceRevision, part;
    };
    struct Volume
    {
        int node{};
        uint32_t densityTexture{};
        float3 boundsMin{}, boundsMax{};
        float maxDensity{1}, densityScale{1};
        float3 albedo{1}, emissionColor{};
        float anisotropy{};
    };

    struct SceneContents
    {
        Vector<SceneTexture> textures{GLOBAL_ALLOC};
        SharedPtr<FTexture> environmentMap;
        String name;
        Vector<Node> nodes{GLOBAL_ALLOC};
        Vector<int> order{GLOBAL_ALLOC};
        Vector<Skin> skins{GLOBAL_ALLOC};
        Vector<String> materialNames{GLOBAL_ALLOC};
        Vector<GSMaterial> materials{GLOBAL_ALLOC};
        Vector<Clip> clips{GLOBAL_ALLOC};
        Vector<Track> tracks{GLOBAL_ALLOC};
        Vector<SceneCamera> cameras{GLOBAL_ALLOC};
        Vector<SceneLight> lights{GLOBAL_ALLOC};
        float3 environment{0.32f, 0.38f, 0.45f};
        float3 environmentTint{1};
        float environmentPower{1}, environmentAzimuth{};
        float exposure{};
        String sdrView;
    };

    template <typename Fn>
    void RemapTextures(GSMaterial& m, Fn remap)
    {
        for (auto field :
             {&GSMaterial::baseColorTexture, &GSMaterial::emissiveTexture, &GSMaterial::metallicRoughnessTexture,
              &GSMaterial::normalTexture, &GSMaterial::transmissionTexture, &GSMaterial::specularTexture,
              &GSMaterial::specularColorTexture, &GSMaterial::anisotropyTexture, &GSMaterial::sheenColorTexture,
              &GSMaterial::sheenRoughnessTexture, &GSMaterial::clearcoatTexture,
              &GSMaterial::clearcoatRoughnessTexture})
            if (m.*field != UINT32_MAX)
                m.*field = remap(m.*field);
    }
    struct MeshInstance
    {
        int node{}, material{}, skin{-1};
        uint32_t mesh{};
    };
    struct FImportedScene : SceneContents
    {
        Vector<Mesh> meshes{GLOBAL_ALLOC};
        Vector<MeshInstance> instances{GLOBAL_ALLOC};
        Vector<Volume> volumes{GLOBAL_ALLOC};
    };
} // namespace Asset
