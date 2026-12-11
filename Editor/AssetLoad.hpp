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

    struct AssetLoad
    {
        enum class Kind
        {
            Open,
            Append,
            Volume,
            Rebake,
            Environment,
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
        std::shared_ptr<ProjectLibrary> library;
        JobSystem* libraryJobs{};
        std::optional<ProjectAsset> projectAsset;
        String modelPart;
        bool bindClip{};
        ClipDrop drop;
        uint64_t relinkClip{};
        Optional<float3> placement;
        int placementRoot{-1};
        bool copySource{};
        std::vector<SharedPtr<const FTexture>> uploadImages;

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
        Vector<Texture> textures{GLOBAL_ALLOC};
        Vector<Geometry> geometry{GLOBAL_ALLOC};
        FEnvironmentLighting lighting;
        size_t environmentStart{}, submitted{}, ready{};
        bool reserved{};
        explicit AssetLoad(Kind kind, char const* path) : kind(kind), path(path) {}
        size_t Total() const { return textures.size() + geometry.size(); }
        String ResourceName(size_t index) const;
        void GeneratePrimitive();
        void Prepare(bool meshShaders, JobSystem* workers);
        std::pair<uint32_t, uint32_t> DescriptorCounts(GPUScene& gpu) const;
        bool NeedsMoreDescriptors(GPUScene& gpu) const;
        bool Submit(GPUScene& gpu);
        void Discard(GPUScene& gpu);
    };
} // namespace Editor
