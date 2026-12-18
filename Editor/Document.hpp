#pragma once
#include "Scene.hpp"

namespace Editor
{
    // Order is part of the versioned document format. GPU slots and evaluated poses are transient.
    enum class Section
    {
        Settings,
        Order,
        Nodes,
        Skins,
        Materials,
        Textures,
        Meshes,
        Instances,
        Volumes,
        Cameras,
        Lights,
        Clips,
        Tracks,
        Components,
        Count
    };
    using SectionMask = uint32_t;
    constexpr SectionMask Fields(Section s) { return 1u << unsigned(s); }
    constexpr SectionMask allFields = (1u << unsigned(Section::Count)) - 1;
    struct ProbeReference
    {
        ProbeRegion region;
        uint64_t owner{};
        String file;
    };
    struct LightmapReference
    {
        SceneLightmap lightmap;
        String file;
        bool present{};
    };
    struct DocumentRow
    {
        uint64_t id{};
        std::vector<uint8_t> values;
        SharedPtr<const Asset::Mesh> mesh;
        SharedPtr<const FTexture> image;
        std::vector<ProbeRegion> probes;
        SceneLightmap lightmap;
        RenderSettings renderSettings;
        bool operator==(DocumentRow const&) const = default;
    };
    using RowPtr = SharedPtr<const DocumentRow>;
    using DocumentImage = std::array<std::vector<RowPtr>, size_t(Section::Count)>;
    void CaptureDocument(SceneData& scene, uint64_t& nextID, DocumentImage& image, SectionMask fields);
    bool DecodeDocument(DocumentImage const& image, SceneData& scene);
    bool SaveDocumentFile(char const* path, DocumentImage const& image, String& error, String const& assetFolder = {});
    bool LoadDocumentFile(char const* path, SceneData& scene, String& error);
    bool SaveModelTemplate(char const* path, DocumentImage const& image, String& error, bool cacheProduct = false);
    bool LoadModelTemplate(char const* path, SceneData& scene, String& error);
    bool IsDocumentPath(char const* path);
    class ProjectLibrary;
    bool LoadProjectDocument(char const* path, SceneData& scene, String& error, std::shared_ptr<ProjectLibrary>& library,
                             JobSystem* workers, std::atomic_bool const& cancel);
    bool CookDesktopScene(char const* path, DocumentImage const& image, String& error, ProjectLibrary* library = nullptr);
    bool LoadCookedScene(char const* path, SceneData& scene, String& error);
    bool IsCookedScenePath(char const* path);

    struct RecordChange
    {
        Section section;
        size_t index;
        RowPtr before, after;
        // Empty for insertion/removal of an entire record.
        std::vector<StringView> fields;
    };
    enum class ChangeOrigin
    {
        Edit,
        Undo,
        Redo
    };
    struct DocumentEdit
    {
        String label;
        std::vector<RecordChange> changes;
        uint64_t revision{};
        bool NeedsProbeSourceCheck(SceneData const& scene) const;
    };
    bool ApplyPropertyEdit(SceneData& scene, DocumentEdit const& edit, bool forward);
    class DocumentHistory
    {
    public:
        void Reset(SceneData& scene);
        uint64_t AllocateID() { return nextID++; }
        void EmbedHistoricalAssets(ProjectLibrary const& library);
        void RemapForAppend(SceneData& incoming);
        bool Commit(SceneData& scene, String label, SectionMask fields);
        DocumentEdit const* Step(bool redo) const;
        DocumentImage Destination(bool redo) const;
        void Accept(bool redo);
        void MarkSaved() { saved = Revision(); }
        bool Modified() const { return saved != Revision(); }
        DocumentImage const& Current() const { return current; }
        // Synchronous observers may inspect stable IDs, authored record fields and edit origin.
        std::function<void(DocumentEdit const&, ChangeOrigin)> changed;

    private:
        uint64_t Revision() const { return cursor ? entries[cursor - 1].revision : 0; }
        DocumentImage current;
        std::vector<DocumentEdit> entries;
        size_t cursor{};
        uint64_t nextID{1}, nextRevision{1}, saved{};
    };
} // namespace Editor
