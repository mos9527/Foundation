#pragma once
#include <Asset/Importer/Volume.hpp>
#include <Renderer/GPUScene/GPUSceneBuffer.hpp>
#include <atomic>
#include "Scene.hpp"
#include "ProjectLibrary.hpp"

namespace Editor
{
    enum class PrimitiveType
    {
        Cube,
        Plane,
        UVSphere,
        UniformVolume
    };
    struct UVSphereSettings
    {
        static constexpr int minRings = 2, maxRings = 128, minSegments = 3, maxSegments = 256;
        int rings{16}, segments{32};
        bool smoothNormals{true};
    };

    struct EnvironmentHandles
    {
        TextureHandle marginal, conditional, panorama, specular, sky;
    };

    struct AssetLoad
    {
        enum class Kind
        {
            Open,
            Append,
            Volume,
            Rebake,
            Environment,
            Lighting,
            Primitive,
            Restore,
            ProjectImport
        };
        Kind kind;
        String path;
        Asset::VolumeImportOptions options;
        PrimitiveType primitive{};
        UVSphereSettings sphere;
        uint64_t document{};
        uint64_t targetID{};
        int historyDirection{};
        String restoreLabel;
        SharedPtr<const FTexture> previousDensity;
        bool foundationScene{};
        bool keepEnvironment{};
        // During a history restore these resources still belong to the published scene.
        Vector<TextureHandle> retainedTextures{GLOBAL_ALLOC};
        uint64_t firstLogLine{};
        int targetNode{-1};
        JobHandle job;
        std::atomic<bool> cancelled{};
        std::atomic<char const*> stage{"Reading asset"};
        String error;
        SceneData data;
        SharedPtr<ProjectLibrary> library;
        JobSystem* libraryJobs{};
        Optional<ProjectAsset> projectAsset;
        String modelPart;
        bool bindClip{};
        ClipDrop drop;
        uint64_t relinkClip{};
        Optional<float3> placement;
        int placementRoot{-1};
        bool copySource{};
        Vector<SharedPtr<const FTexture>> uploadImages{GLOBAL_ALLOC};

        struct Texture
        {
            String name;
            FTexture const* image;
            FSerializedTexture descriptor;
            TextureHandle handle{};
        };
        struct Geometry
        {
            SharedPtr<const CookedGeometry> upload;
            bool retained{};
        };
        struct LightmapMeshUpload
        {
            SharedPtr<const Asset::Mesh> original;
            SharedPtr<const Asset::Mesh> cooked;
            SharedPtr<const CookedGeometry> upload;
            GeometryHandle handle{};
            bool retained{};
        };
        Map<WeakPtr<const Asset::Mesh>, Scene::LightmapMesh, std::owner_less<>> retainedLightmapMeshes{GLOBAL_ALLOC};
        Vector<Texture> textures{GLOBAL_ALLOC};
        Vector<Geometry> geometry{GLOBAL_ALLOC};
        Vector<LightmapMeshUpload> lightmapGeometry{GLOBAL_ALLOC};
        SharedPtr<const struct LightmapResult> lightmapData;
        FEnvironmentLighting lighting;
        FEnvironmentSunSettings sunSettings{};
        FEnvironmentProducts environmentProducts{};
        EnvironmentHandles reuseEnvironment{};
        Optional<RendererKind> initialPipeline;
        bool interactive{}, rayQueries{};
        size_t environmentStart{}, submitted{}, ready{};
        EnvironmentHandles PublishEnvironment(Scene& scene) const;
        bool reserved{};
        explicit AssetLoad(Kind kind, char const* path) : kind(kind), path(path) {}
        size_t Total() const { return textures.size() + geometry.size() + lightmapGeometry.size(); }
        String ResourceName(size_t index) const;
        void GeneratePrimitive();
        void Prepare(JobSystem* workers);
        Tuple<uint32_t, uint32_t, uint32_t> DescriptorCounts(Scene& scene) const;
        bool NeedsMoreDescriptors(Scene& scene) const;
        bool Submit(Scene& scene);
        void CheckUploads(GPUScene& gpu);
        void Discard(GPUScene& gpu);
    };
} // namespace Editor
