#pragma once
#include <Core/UUID.hpp>
#include <Resource/Precompute.hpp>
#include <filesystem>
#include <mutex>
#include "CookedGeometry.hpp"
#include "ModelCatalog.hpp"

namespace Editor
{
    enum class AssetType
    {
        Model,
        Texture,
        Environment,
        Script,
        Audio
    };
    struct ClipDrop
    {
        uint64_t player{}, track{}, root{};
        float start{};
    };
    struct ProjectAsset
    {
        String id, path; // Stable sidecar ID and UTF-8 path relative to the source folder.
        AssetType type{};
        bool mipmaps{};
        Map<String, String> dependencies{GLOBAL_ALLOC}; // Original external URI to stable project asset ID.
        SharedPtr<const ModelCatalog> catalog;
    };

    SharedPtr<ProjectLibrary> OpenBatchProject(char const* path, String& error);

    // A folder selects its only document, or creates a project when it has none.
    enum class ProjectChoice { Ready, ChooseDocument, Failed };
    ProjectChoice ResolveProject(char const* input, String& document, String& error);
    bool LoadEditorProject(char const* path, SceneData& scene, String& error, SharedPtr<ProjectLibrary>& library,
                           JobSystem* workers, std::atomic_bool const& cancel);

    class ProjectLibrary : public std::enable_shared_from_this<ProjectLibrary>
    {
    public:
        static SharedPtr<ProjectLibrary> Open(char const* document, String const& folder, bool create,
                                              String& error);
        // Loose documents and projects share the same local bake store. No asset scan is required.
        static bool SaveSceneSource(char const* document, StringView json, SceneData const& scene, String& error);
        static void LoadBakedLighting(char const* document, SceneData& scene);
        bool InstallScript(String const& name, String const& source, ProjectAsset& asset, String& error,
                           bool preserveSource = false);
        bool ImportEmbeddedAssets(SceneData& scene, String& error);
        bool ReadModules(Vector<ScriptModule>& modules, String& error) const;
        bool ReadScript(String const& id, String& name, String& source, String& error) const;
        bool ReadAudio(String const& id, String& name, AssetBytes& bytes, String& error) const;
        bool ValidateAudio(String const& id, String& error) const;
        bool ValidateScript(String const& id, String& error) const;
        bool CookAssets(String& error);
        bool Scan(String& error);
        bool Import(char const* source, ProjectAsset& asset, String& error);
        bool SetMipmaps(ProjectAsset asset, bool value, String& error);
        using Listing = SharedPtr<const Vector<ProjectAsset>>;
        Listing Entries() const;
        Optional<ProjectAsset> Find(String const& id) const;
        Optional<ProjectAsset> At(std::filesystem::path const& path) const;
        String Source(ProjectAsset const& asset) const;
        String Status(String const& id) const;
        void SetStatus(String const& id, String status);
        // Resolves an external image into the editable row. Cached GPU payloads are separate.
        bool RefreshTexture(SceneTexture& row, bool gamma, String& error, bool force = false, bool requireCache = false);
        SharedPtr<const FTexture> MaterialTexture(SceneTexture const& row, JobSystem* background,
                                                  String* error = nullptr);
        // Streamable material chains require a published product. Other images can use the
        // generated value after a cache write failure.
        // Batch cooking also checks the diagnostic to require a persistent product.
        SharedPtr<const FTexture> Texture(SharedPtr<const FTexture> source, bool mipmaps, JobSystem* background,
                                          String const& id = {}, String* cacheError = nullptr, StringView revision = {});
        AssetBytes Geometry(Asset::Mesh const& mesh, MeshUsage usage, String* cacheError = nullptr,
                                      StringView name = {});
        bool Environment(FTexture const& image, FEnvironmentLighting& out, JobSystem* workers, String* cacheError = nullptr,
                         FEnvironmentSunSettings sun = {}, FEnvironmentProducts requested = {});
        SharedPtr<FTexture> EnvironmentSource(ProjectAsset const& asset, bool force, String* cacheError = nullptr);
        // No selection loads the complete template. An empty local ID places the default scene.
        bool Model(ProjectAsset const& asset, SceneData& data, JobSystem* workers, std::atomic_bool const& cancel,
                   String& error, bool force = false, String const* selection = nullptr, bool requireCache = false);
        static bool AssignMaterial(SceneData& scene, uint64_t slotID, SceneData& material, DocumentHistory& history);
        static bool BindClip(SceneData& scene, SceneData const& model, String const& part, uint64_t root,
                             uint64_t replace, String& error);
        static bool DropClip(SceneData& scene, SceneData const& model, String const& part, ClipDrop drop,
                             DocumentHistory& history, String& error);
        static bool RefreshClips(SceneData& scene, SceneData const& model, String const& id);
        static bool UpdateModel(SceneData& scene, SceneData const& model, String const& id);
        static String Text(std::filesystem::path const& path);

    private:
        bool InstallSource(String const& name, Span<const uint8_t> bytes, AssetType type, ProjectAsset& asset,
                           String& error, bool preserveSource);
        static bool Instantiate(ModelCatalog const& catalog, String const& localID, SceneData& data, String& error);
        void RefreshListing();
        std::mutex importMutex;
        FUUID FileDigest(std::filesystem::path const& file, bool force, AssetBytes* generation = nullptr);
        std::filesystem::path sources, products;
        mutable std::mutex mutex;
        Map<String, ProjectAsset> byID{GLOBAL_ALLOC};
        Listing listing;
        Map<String, String> byPath{GLOBAL_ALLOC}, statuses{GLOBAL_ALLOC};
        Map<String, Vector<String>> pending{GLOBAL_ALLOC};
    };
} // namespace Editor
