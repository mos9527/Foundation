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
    };
    struct ProbeDocument
    {
        SceneProbes settings;
        Vector<ProbeReference> regions{GLOBAL_ALLOC};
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
        Vector<uint8_t> values{GLOBAL_ALLOC};
        SharedPtr<const Asset::Mesh> mesh;
        SharedPtr<const FTexture> image;
        Vector<ProbeRegion> probeRegions{GLOBAL_ALLOC};
        SceneProbes probes;
        SceneLightmap lightmap;
        RenderSettings renderSettings;
        bool operator==(DocumentRow const&) const = default;
    };
    using RowPtr = SharedPtr<const DocumentRow>;
    struct DocumentImage
    {
        static constexpr size_t count = size_t(Section::Count);
        Array<Vector<RowPtr>, count> sections = []<size_t... I>(std::index_sequence<I...>)
        {
            return Array<Vector<RowPtr>, count>{((void)I, Vector<RowPtr>(GLOBAL_ALLOC))...};
        }(std::make_index_sequence<count>{});

        Vector<RowPtr>& operator[](size_t i) { return sections[i]; }
        Vector<RowPtr> const& operator[](size_t i) const { return sections[i]; }
        auto begin() { return sections.begin(); }
        auto end() { return sections.end(); }
        auto begin() const { return sections.begin(); }
        auto end() const { return sections.end(); }
        constexpr size_t size() const { return count; }
        bool operator==(DocumentImage const&) const = default;
    };
    void CaptureDocument(SceneData& scene, uint64_t& nextID, DocumentImage& image, SectionMask fields);
    bool DecodeDocument(DocumentImage const& image, SceneData& scene);
    bool SaveDocumentFile(char const* path, DocumentImage const& image, String& error, String const& assetFolder = {});
    bool LoadDocumentFile(char const* path, SceneData& scene, String& error);
    bool SaveModelTemplate(char const* path, DocumentImage const& image, String& error, bool cacheProduct = false);
    bool LoadModelTemplate(char const* path, SceneData& scene, String& error);
    bool IsDocumentPath(char const* path);
    class ProjectLibrary;
    bool LoadProjectDocument(char const* path, SceneData& scene, String& error, SharedPtr<ProjectLibrary>& library,
                             JobSystem* workers, std::atomic_bool const& cancel, bool allowStaleLighting = false);
    bool CookDesktopScene(char const* path, DocumentImage const& image, String& error, ProjectLibrary* library = nullptr);
    bool LoadCookedScene(char const* path, SceneData& scene, String& error);
    bool IsCookedScenePath(char const* path);

    struct RecordChange
    {
        Section section;
        size_t index;
        RowPtr before, after;
        // Empty for insertion/removal of an entire record.
        Vector<StringView> fields{GLOBAL_ALLOC};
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
        Vector<RecordChange> changes{GLOBAL_ALLOC};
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
        // Only the listed live nodes were transformed; the hierarchy is unchanged.
        bool CommitTransforms(SceneData& scene, String label, Span<const int> nodes);
        DocumentEdit const* Step(bool redo) const;
        DocumentImage Destination(bool redo) const;
        void Accept(bool redo);
        void MarkSaved() { saved = Revision(); }
        bool Modified() const { return saved != Revision(); }
        DocumentImage const& Current() const { return current; }
        // Synchronous observers may inspect stable IDs, authored record fields and edit origin.
        std::function<void(DocumentEdit const&, ChangeOrigin)> changed;

    private:
        bool Push(DocumentEdit&& edit);
        uint64_t Revision() const { return cursor ? entries[cursor - 1].revision : 0; }
        DocumentImage current;
        Vector<DocumentEdit> entries{GLOBAL_ALLOC};
        size_t cursor{};
        uint64_t nextID{1}, nextRevision{1}, saved{};
    };
} // namespace Editor
