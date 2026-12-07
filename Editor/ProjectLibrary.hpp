#pragma once
#include <Core/UUID.hpp>
#include <Resource/Precompute.hpp>
#include <condition_variable>
#include <filesystem>
#include <map>
#include <mutex>
#include "CookedGeometry.hpp"

namespace Editor
{
    enum class AssetType
    {
        Model,
        Texture,
        Environment,
        Script
    };
    struct ProjectAsset
    {
        String id, path; // Stable sidecar ID and UTF-8 path relative to the source folder.
        AssetType type{};
        bool mipmaps{};
        std::map<String, String> dependencies; // Original external URI to stable project asset ID.
    };

    std::shared_ptr<ProjectLibrary> OpenBatchProject(char const* path, String& error);

    class ProjectLibrary : public std::enable_shared_from_this<ProjectLibrary>
    {
    public:
        static std::shared_ptr<ProjectLibrary> Open(char const* document, String const& folder, bool create,
                                                    String& error);
        bool InstallScript(String const& name, String const& source, ProjectAsset& asset, String& error,
                           bool preserveSource = false);
        bool ImportEmbeddedScripts(std::vector<ScriptComponent>& components, String& error);
        bool ReadScript(String const& id, String& name, String& source, String& error) const;
        bool ValidateScript(String const& id, String& error) const;
        bool CookAssets(String& error);
        bool Scan(String& error);
        bool Import(char const* source, ProjectAsset& asset, String& error);
        bool SetMipmaps(ProjectAsset asset, bool value, String& error);
        using Listing = std::shared_ptr<const std::vector<ProjectAsset>>;
        Listing Entries() const;
        std::optional<ProjectAsset> Find(String const& id) const;
        std::optional<ProjectAsset> At(std::filesystem::path const& path) const;
        String Source(ProjectAsset const& asset) const;
        String Status(String const& id) const;
        void SetStatus(String const& id, String status);
        // Resolves an external image into the editable row. Cached GPU payloads are separate.
        bool RefreshTexture(SceneTexture& row, bool gamma, String& error, bool force = false);
        SharedPtr<const FTexture> Texture(SharedPtr<const FTexture> source, bool mipmaps, JobSystem* background,
                                          String const& id = {});
        std::vector<uint8_t> Geometry(Asset::Mesh const& mesh, MeshUsage usage);
        bool Environment(FTexture const& image, FEnvironmentLighting& out, JobSystem* workers);
        SharedPtr<FTexture> EnvironmentSource(ProjectAsset const& asset, bool force);
        bool Model(ProjectAsset const& asset, SceneData& data, JobSystem* workers, std::atomic_bool const& cancel,
                   String& error, bool force = false);
        static bool UpdateModel(SceneData& scene, SceneData const& model, String const& id);
        static String Text(std::filesystem::path const& path);

    private:
        FUUID FileDigest(std::filesystem::path const& file, bool force);
        std::filesystem::path sources, products;
        mutable std::mutex mutex;
        std::map<String, ProjectAsset> byID;
        Listing listing;
        std::map<String, String> byPath, statuses;
        std::map<String, std::vector<String>> pending;
        std::condition_variable completed;
    };
} // namespace Editor
