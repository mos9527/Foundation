#include "Wave.hpp"
#include "ProductCache.hpp"
#include <Asset/Importer/Gltf.hpp>
#include <SDL3/SDL.h>
#include <condition_variable>
#include <fstream>
#include <iomanip>
#include <lua.hpp>
#include <sstream>

namespace Editor
{
    namespace fs = std::filesystem;
    using namespace DocumentIO;
    namespace
    {
        using OStringStream =
            std::basic_ostringstream<char, std::char_traits<char>, Foundation::Core::StlDefaultAllocator<char>>;
        String ID(FUUID uuid)
        {
            char text[40];
            return uuid.Format(text, sizeof(text));
        }
        String Hash(Span<const uint8_t> bytes) { return ID(FUUID::FromBytes(bytes.data(), bytes.size())); }
        AssetBytes Read(fs::path const& path)
        {
            return AssetBytes::Open(ProjectLibrary::Text(path));
        }
        bool Publish(fs::path const& path, Span<const uint8_t> bytes, bool newOnly = false,
                     std::function<bool()> const& validExisting = {}, String* diagnostic = nullptr)
        {
            auto tmp = path;
            tmp += Format(".{}.tmp", ID(FUUID::Generate())).c_str();
            auto tempName = ProjectLibrary::Text(tmp);
            auto name = ProjectLibrary::Text(path);
            String error;
            auto* file = SDL_IOFromFile(tempName.c_str(), "wb");
            if (!file)
                error = Format("Could not open temporary file for {} ({}).", name, SDL_GetError());
            else
            {
                if (SDL_WriteIO(file, bytes.data(), bytes.size()) != bytes.size())
                    error = Format("Could not write temporary file for {} ({}).", name, SDL_GetError());
                if (!SDL_CloseIO(file) && error.empty())
                    error = Format("Could not close temporary file for {} ({}).", name, SDL_GetError());
            }
            std::error_code ec;
            if (error.empty())
            {
                if (validExisting)
                    error = InstallCacheFile(tmp, path, validExisting);
                else if (newOnly)
                {
                    fs::create_hard_link(tmp, path, ec);
                    if (ec && ec != std::errc::file_exists)
                        fs::copy_file(tmp, path, fs::copy_options::none, ec);
                    if (ec && ec != std::errc::file_exists)
                        error = Format("Could not create {} ({}: {}).", name, ec.value(), ec.message());
                }
                else if (!(ec = Platform::ReplaceFileGeneration(tempName, name)))
                    return true;
                else
                    error = Format("Could not replace {} ({}).", name, ec.message());
            }
            else if (validExisting && validExisting())
                error.clear();
            std::error_code ignored;
            fs::remove(tmp, ignored);
            if (diagnostic)
                *diagnostic = error;
            else if (!error.empty())
                LOG(Editor, LogWarn, "{}", error);
            return error.empty();
        }
        bool Fail(String& error, String message)
        {
            error = std::move(message);
            return false;
        }
        fs::path Canonical(fs::path const& path)
        {
            std::error_code ec;
            return fs::weakly_canonical(path, ec);
        }
        bool Inside(fs::path const& root, fs::path const& file)
        {
            auto base = Canonical(root), target = Canonical(file);
            if (base.empty() || target.empty())
                return false;
            auto rel = target.lexically_relative(base);
            return !rel.empty() && rel != "." && *rel.begin() != "..";
        }
        Optional<AssetType> Type(fs::path const& path)
        {
            auto ext = ProjectLibrary::Text(path.extension());
            std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            if (ext == ".gltf" || ext == ".glb")
                return AssetType::Model;
            if (ext == ".wav")
                return AssetType::Audio;
            if (ext == ".lua")
                return AssetType::Script;
            if (ext == ".hdr")
                return AssetType::Environment;
            if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".bmp")
                return AssetType::Texture;
            return {};
        }
        bool ValidID(StringView id)
        {
            if (id.size() != 36)
                return false;
            for (size_t i = 0; i < id.size(); ++i)
                if (i == 8 || i == 13 || i == 18 || i == 23 ? id[i] != '-'
                                                            : !std::isxdigit(static_cast<unsigned char>(id[i])))
                    return false;
            return true;
        }
        bool Meta(fs::path const& path, String const& id, bool mips, bool newOnly,
                  Map<String, String> const& deps = Map<String, String>(GLOBAL_ALLOC),
                  ModelCatalog const* catalog = nullptr)
        {
            auto text = Format("id {}\ngenerateMipmaps {}\n", id, int(mips));
            for (auto const& [uri, target] : deps)
            {
                OStringStream line;
                line << "dependency " << std::quoted(uri.c_str()) << ' ' << target.c_str() << '\n';
                text += line.str();
            }
            if (catalog)
                text += "catalog " + catalog->Encode() + "\n";
            return Publish(path, {reinterpret_cast<uint8_t const*>(text.data()), text.size()}, newOnly);
        }
        template <class A, class T>
        void Image(A& a, T& t)
        {
            a(t.magic, t.header, t.header10);
            a.array(t.bytes);
        }
        bool Store(fs::path const& path, Span<const uint8_t> bytes,
                   std::function<bool()> const& useExisting = {}, String* error = nullptr)
        {
            return Publish(path, bytes, false, useExisting, error);
        }

        // A document selects one pair of immutable lighting products. The selection lives
        // entirely in Library, including the editor's source hash (distinct from FLM's).
        constexpr uint32_t bakeIndexVersion = 1;
        fs::path BakeIndex(fs::path const& document)
        {
            std::error_code ec;
            auto root = fs::absolute(document, ec).parent_path();
            auto library = root / "Library";
            auto baked = library / "Baked";
            auto index = baked / document.filename();
            index += ".bakes";
            if (ec || !Inside(root, library) || !Inside(library, baked) || !Inside(baked, index))
                return {};
            return index;
        }

        bool StoreChanged(fs::path const& path, Span<const uint8_t> bytes, String& error)
        {
            auto previous = Read(path);
            if (previous && std::ranges::equal(previous.Bytes(), bytes))
                return true;
            return Store(path, bytes, {}, &error);
        }

        bool StoreBake(fs::path const& directory, char const* extension, Span<const uint8_t> bytes,
                       FUUID& id, String& error)
        {
            id = FUUID::FromBytes(bytes.data(), bytes.size());
            auto path = directory / (ID(id) + extension).c_str();
            if (!Inside(directory, path))
                return Fail(error, "Invalid lighting cache path.");
            return StoreChanged(path, bytes, error);
        }

        AssetBytes ReadBake(fs::path const& directory, FUUID id, char const* extension)
        {
            auto path = directory / (ID(id) + extension).c_str();
            if (!Inside(directory, path))
                return {};
            auto bytes = Read(path);
            if (!bytes || FUUID::FromBytes(bytes.data(), bytes.size()) != id)
                return {};
            return bytes;
        }

        template <class T>
        struct BakeResult
        {
            T value{};
            String error; // A usable value with an error means only persistence failed.
        };

        // Active entries live only until the calling thread finishes. Waiters share its
        // result, including an in-memory bake when the cache directory is unwritable.
        template <class T>
        struct ActiveBakes
        {
            struct Entry
            {
                BakeResult<T> result;
                std::atomic<bool> ready{};
            };
            inline static std::mutex mutex;
            inline static Map<fs::path, SharedPtr<Entry>> active{GLOBAL_ALLOC};

            template <class Fn>
            static BakeResult<T> Run(fs::path const& path, Fn&& work)
            {
                std::unique_lock lock(mutex);
                auto [it, owner] = active.try_emplace(path);
                if (owner)
                    it->second = ConstructShared<Entry>(GLOBAL_ALLOC);
                auto entry = it->second;
                lock.unlock();
                if (!owner)
                {
                    entry->ready.wait(false);
                    return entry->result;
                }
                entry->result = work();
                lock.lock();
                active.erase(it);
                bool shared = entry.use_count() > 1;
                lock.unlock();
                entry->ready.store(true);
                entry->ready.notify_all();
                if (shared)
                    return entry->result;
                return std::move(entry->result);
            }
        };

        template <class T, class Decode, class Bake>
        BakeResult<T> GetProduct(fs::path const& path, Decode decode, Bake bake)
        {
            return ActiveBakes<T>::Run(path, [&]
            {
                auto load = [&]() -> T
                {
                    auto bytes = Read(path);
                    if (bytes.empty())
                        return {};
                    Reader reader{bytes.Bytes()};
                    reader.backing = bytes;
                    auto value = decode(reader);
                    return reader.Done() ? std::move(value) : T{};
                };
                std::error_code ec;
                if (fs::is_regular_file(path, ec))
                {
                    BakeResult<T> hit{load()};
                    if (!hit.value)
                        hit.error = Format("Cannot read product {}.", ProjectLibrary::Text(path));
                    return hit;
                }
                Vector<uint8_t> bytes(GLOBAL_ALLOC);
                Writer writer{bytes};
                BakeResult<T> result;
                result.value = bake(writer, result.error);
                if (!result.value)
                    return result;

                if (Store(path, bytes, [&] { return fs::is_regular_file(path, ec); }, &result.error))
                {
                    result.value = load();
                    if (!result.value)
                        result.error = Format("Cannot map published product {}.", ProjectLibrary::Text(path));
                }
                if (!result.error.empty())
                    LOG(Editor, LogWarn, "{}", result.error);
                return result;
            });
        }

        // Separate library handles can import the same template. Each caller keeps
        // its own editable scene and cancellation flag, then loads the completed file.
        class ModelBuildLock
        {
            inline static std::mutex mutex;
            inline static std::condition_variable changed;
            inline static Set<fs::path> building{GLOBAL_ALLOC};
            fs::path path;
        public:
            explicit ModelBuildLock(fs::path file) : path(std::move(file))
            {
                std::unique_lock lock(mutex);
                changed.wait(lock, [&] { return building.insert(path).second; });
            }
            ModelBuildLock(ModelBuildLock const&) = delete;
            ModelBuildLock& operator=(ModelBuildLock const&) = delete;
            ~ModelBuildLock()
            {
                {
                    std::lock_guard lock(mutex);
                    building.erase(path);
                }
                changed.notify_all();
            }
        };
        String ImageKey(FTexture const& image)
        {
            Vector<uint8_t> key(GLOBAL_ALLOC);
            Writer{key}(image.header, image.header10, image.bytes.ContentID());
            return Hash(key);
        }
        String MeshKey(Asset::Mesh const& mesh)
        {
            Vector<uint8_t> bytes(GLOBAL_ALLOC);
            Writer key{bytes};
            key(mesh.vertices.ContentID(), mesh.indices.ContentID());
            if (!mesh.lightmapUV.empty())
                key(mesh.lightmapUV.ContentID());
            key(mesh.weights.ContentID(), mesh.joints.ContentID());
            for (auto const& target : mesh.targets)
                key(target.positions.ContentID(), target.normals.ContentID(), target.tangents.ContentID());
            if (mesh.curve)
                key(mesh.curve->bounds, mesh.curve->leaves.ContentID());
            return Hash(bytes);
        }
    } // namespace

    String ProjectLibrary::Text(fs::path const& path)
    {
        auto s = path.generic_u8string();
        return {reinterpret_cast<char const*>(s.data()), s.size()};
    }

    bool ProjectLibrary::SaveSceneSource(char const* document, StringView json, SceneData const& scene, String& error)
    {
        error.clear();
        auto source = fs::u8path(document);
        auto index = BakeIndex(source);
        auto directory = index.parent_path();
        auto& probes = scene.probes.field;
        auto& map = scene.lightmap.field;
        FUUID probeID, mapID;
        std::error_code ec;
        if (probes || map)
        {
            if (index.empty())
                return Fail(error, "Invalid lighting cache directory.");
            fs::create_directories(directory, ec);
            if (ec)
                return Fail(error, Format("Cannot create {}: {}", Text(directory), ec.message()));
            if (probes)
            {
                Vector<uint8_t> bytes(GLOBAL_ALLOC);
                if (!EncodeProbeVolume(*probes, bytes))
                    return Fail(error, "Invalid probe field.");
                if (!StoreBake(directory, ".fapv", bytes, probeID, error))
                    return false;
            }
            if (map)
            {
                Vector<uint8_t> bytes(GLOBAL_ALLOC);
                if (!EncodeLightmap(*map, bytes))
                    return Fail(error, "Invalid lightmap.");
                if (!StoreBake(directory, ".flm", bytes, mapID, error))
                    return false;
            }
        }

        // Do not touch the source on a bake-only save. A failed source write must not
        // switch the previous document's cache selection.
        if (!StoreChanged(source, {reinterpret_cast<uint8_t const*>(json.data()), json.size()}, error))
            return false;
        if (!probes && !map && (index.empty() || !fs::exists(index, ec)))
        {
            if (ec)
                return Fail(error, Format("Cannot check {}: {}", Text(index), ec.message()));
            return true;
        }
        Vector<uint8_t> selection(GLOBAL_ALLOC);
        Writer{selection}(bakeIndexVersion, probeID, mapID, map ? scene.lightmap.sceneHash : uint64_t{});
        return StoreChanged(index, selection, error);
    }

    void ProjectLibrary::LoadBakedLighting(char const* document, SceneData& scene)
    {
        auto index = BakeIndex(fs::u8path(document));
        if (index.empty())
            return;
        auto selection = Read(index);
        Reader reader{selection.Bytes()};
        uint32_t version{};
        FUUID probeID, mapID;
        uint64_t sceneHash{};
        reader(version, probeID, mapID, sceneHash);
        if (!reader.Done() || version != bakeIndexVersion)
            return;

        // Cache misses are independent. Never change authored settings to fit a cached field.
        auto directory = index.parent_path();
        if (!probeID.IsNil())
        {
            auto bytes = ReadBake(directory, probeID, ".fapv");
            auto field = ConstructShared<FProbeVolume>(GLOBAL_ALLOC);
            if (!bytes || !DecodeProbeVolume(bytes.Bytes(), *field, bytes))
                scene.probeIssue = "Cached probe field unavailable. Rebake to restore it.";
            else
                scene.probes.field = std::move(field);
        }
        if (!mapID.IsNil())
        {
            auto bytes = ReadBake(directory, mapID, ".flm");
            auto map = ConstructShared<FLightmap>(GLOBAL_ALLOC);
            if (!bytes || !DecodeLightmap(bytes.Bytes(), *map))
                scene.lightmapIssue = "Cached lightmap unavailable. Rebake to restore it.";
            else
            {
                scene.lightmap.sceneHash = sceneHash;
                scene.lightmap.field = std::move(map);
            }
        }
        scene.DiscardStaleBakes();
        if (!scene.probeIssue.empty())
            LOG(Editor, LogWarn, "{}: {}", document, scene.probeIssue);
        if (!scene.lightmapIssue.empty())
            LOG(Editor, LogWarn, "{}: {}", document, scene.lightmapIssue);
    }

    ProjectChoice ResolveProject(char const* input, String& document, String& error)
    {
        error.clear();
        document.clear();
        std::error_code ec;
        const auto requested = fs::u8path(input);
        auto root = fs::canonical(requested, ec);
        if (ec == std::errc::no_such_file_or_directory && !IsDocumentPath(input))
        {
            fs::create_directories(requested, ec);
            if (ec)
            {
                error = Format("Cannot create project folder {}. {}", input, ec.message());
                return ProjectChoice::Failed;
            }
            root = fs::canonical(requested, ec);
        }
        if (!ec && fs::is_regular_file(root, ec) && IsDocumentPath(input))
        {
            document = ProjectLibrary::Text(root);
            return ProjectChoice::Ready;
        }
        if (ec || !fs::is_directory(root, ec))
        {
            error = Format("Could not open {} as a project folder or .fndoc file.", input);
            return ProjectChoice::Failed;
        }
        for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
        {
            auto path = ProjectLibrary::Text(it->path());
            if (!IsDocumentPath(path.c_str()) || !it->is_regular_file(ec))
                continue;
            if (!document.empty())
            {
                document.clear();
                return ProjectChoice::ChooseDocument;
            }
            document = std::move(path);
        }
        if (ec)
        {
            error = Format("Cannot scan project folder {}. {}", input, ec.message());
            return ProjectChoice::Failed;
        }
        if (!document.empty())
            return ProjectChoice::Ready;
        auto name = root.filename();
        name += ".fndoc";
        auto path = root / name;
        auto assets = root / "Assets";
        if (root == root.root_path() || !Inside(root, assets) || !Inside(root, root / "Library"))
        {
            error = "Choose a project folder with local Assets and Library directories.";
            return ProjectChoice::Failed;
        }
        fs::create_directories(assets, ec);
        constexpr char initial[] = "{\n  \"format\": \"Foundation Scene\",\n  \"version\": 1,\n  \"assetFolder\": \"Assets\"\n}\n";
        if (ec || !Publish(path, {reinterpret_cast<uint8_t const*>(initial), sizeof(initial) - 1}, true) ||
            !fs::is_regular_file(path, ec))
        {
            error = Format("Cannot create a project in {}.", input);
            return ProjectChoice::Failed;
        }
        document = ProjectLibrary::Text(path);
        return ProjectChoice::Ready;
    }

    SharedPtr<ProjectLibrary> ProjectLibrary::Open(char const* document, String const& folder, bool create,
                                                   String& error)
    {
        std::error_code ec;
        auto lib = ConstructShared<ProjectLibrary>(GLOBAL_ALLOC);
        auto root = fs::absolute(fs::u8path(document), ec).parent_path();
        auto rel = fs::u8path(folder.c_str());
        lib->sources = Canonical(root / rel);
        auto cache = root / "Library";
        if (ec || rel.is_absolute() || !Inside(root, lib->sources) || !Inside(root, cache) ||
            lib->sources == Canonical(cache) || Inside(cache, lib->sources) || Inside(lib->sources, cache))
        {
            error = "Choose a project-relative source folder separate from Library.";
            return {};
        }
        if (create)
            fs::create_directories(lib->sources, ec);
        if (ec || !fs::is_directory(lib->sources, ec))
        {
            error = Format("Cannot open project source folder {}.", Text(lib->sources));
            return {};
        }
        lib->products = cache / "PCVK-v4";
        if (!Inside(cache, lib->products))
        {
            error = "Invalid project cache directory.";
            return {};
        }
        fs::create_directories(lib->products, ec);
        if (ec)
        {
            error = Format("Cannot create project cache: {}", ec.message());
            return {};
        }
        if (lib->Scan(error))
            return lib;
        return {};
    }

    bool ProjectLibrary::Scan(String& error)
    {
        std::lock_guard importing(importMutex);
        std::error_code ec;
        Map<String, ProjectAsset> ids(GLOBAL_ALLOC);
        Map<String, String> paths(GLOBAL_ALLOC);
        Map<String, String> states(GLOBAL_ALLOC);
        for (fs::recursive_directory_iterator it(sources, ec), end; !ec && it != end; it.increment(ec))
        {
            auto const& item = *it;
            auto const& path = item.path();
            auto type = Type(path);
            if (!type || item.is_symlink(ec) || !item.is_regular_file(ec))
                continue;
            auto meta = path;
            meta += ".meta";
            if (!Inside(sources, meta))
                return Fail(error, "Invalid asset sidecar path.");
            if (!fs::exists(meta, ec) && !Meta(meta, ID(FUUID::Generate()), *type == AssetType::Texture, true))
                return Fail(error, Format("Could not create {}.", Text(meta)));
            MappedInputStream in(Text(meta));
            String field, id, mipField;
            int mips{};
            if (!(in >> field >> id >> mipField >> mips) || field != "id" || !ValidID(id) ||
                (mipField != "generateMipmaps" && mipField != "mipmaps") ||
                (mips != 0 && mips != 1))
                return Fail(error, Format("Invalid asset metadata: {}", Text(meta)));
            auto rel = Text(path.lexically_relative(sources));
            // The old importer wrote "mipmaps 0" for every new texture. Only the current
            // setting records an explicit opt-out. Asset IDs and model dependencies remain authored data.
            bool generateMips = mipField == "generateMipmaps" ? bool(mips) : *type == AssetType::Texture;
            ProjectAsset asset{id, rel, *type, generateMips};
            while (in >> field)
            {
                if (field == "catalog" && *type == AssetType::Model && !asset.catalog)
                {
                    String json;
                    std::getline(in, json);
                    asset.catalog = ModelCatalog::Decode(json);
                    if (!asset.catalog)
                        return Fail(error, Format("Invalid model catalog in {}", Text(meta)));
                    continue;
                }
                String uri, target;
                if (field != "dependency" || !(in >> std::quoted(uri) >> target) || !ValidID(target))
                    return Fail(error, Format("Invalid dependency in {}", Text(meta)));
                asset.dependencies.emplace(std::move(uri), std::move(target));
            }
            if (*type == AssetType::Model && (!asset.catalog || !asset.catalog->hasNodeKeys || !asset.catalog->hasWeightChannels))
            {
                String why;
                auto digest = FileDigest(path, false);
                if (!digest.IsNil())
                    if (auto upgraded = ModelCatalog::Read(Text(path).c_str(), ID(digest), asset.catalog.get(), why))
                        asset.catalog = std::move(upgraded);
                if (asset.catalog && !Meta(meta, asset.id, asset.mipmaps, false, asset.dependencies, asset.catalog.get()))
                    return Fail(error, Format("Cannot save model catalog in {}", Text(meta)));
                if (!asset.catalog)
                    states[asset.id] = "Invalid model";
            }
            if (!ids.emplace(asset.id, asset).second)
                return Fail(error, Format("Duplicate asset ID in {}", Text(meta)));
            paths.emplace(rel, asset.id);
            auto receipt = Read(products / (id + ".state").c_str());
            if (!receipt.empty())
            {
                Reader r{receipt};
                uint64_t size{};
                int64_t time{};
                bool mipmaps{};
                String status;
                r(size, time, mipmaps, status);
                if (r.Done())
                    states[asset.id] = size == item.file_size(ec) &&
                            time == item.last_write_time(ec).time_since_epoch().count() && mipmaps == asset.mipmaps
                        ? status
                        : String("Source changed");
            }
        }
        if (ec)
            return Fail(error, Format("Could not scan {}: {}", Text(sources), ec.message()));
        std::lock_guard lock(mutex);
        for (auto const& [id, saved] : states)
            if (!statuses.contains(id) || statuses[id] != "Cooking BC7")
                statuses[id] = saved;
        byID = std::move(ids);
        byPath = std::move(paths);
        RefreshListing();
        return true;
    }
    void ProjectLibrary::RefreshListing()
    {
        auto sorted = ConstructShared<Vector<ProjectAsset>>(GLOBAL_ALLOC, GLOBAL_ALLOC);
        sorted->reserve(byPath.size());
        for (auto const& [path, id] : byPath)
            sorted->push_back(byID.at(id));
        listing = std::move(sorted);
    }
    ProjectLibrary::Listing ProjectLibrary::Entries() const
    {
        std::lock_guard lock(mutex);
        return listing;
    }
    Optional<ProjectAsset> ProjectLibrary::Find(String const& id) const
    {
        std::lock_guard lock(mutex);
        auto it = byID.find(id);
        if (it == byID.end())
            return {};
        return it->second;
    }
    Optional<ProjectAsset> ProjectLibrary::At(fs::path const& path) const
    {
        auto rel = Text(Canonical(path).lexically_relative(sources));
        std::lock_guard lock(mutex);
        auto it = byPath.find(rel);
        if (it == byPath.end())
            return {};
        return byID.at(it->second);
    }
    String ProjectLibrary::Source(ProjectAsset const& a) const { return Text(sources / fs::u8path(a.path.c_str())); }
    String ProjectLibrary::Status(String const& id) const
    {
        std::lock_guard lock(mutex);
        auto it = statuses.find(id);
        return it == statuses.end() ? String("Available") : it->second;
    }
    void ProjectLibrary::SetStatus(String const& id, String status)
    {
        if (id.empty())
            return;
        std::lock_guard lock(mutex);
        auto asset = byID.find(id);
        if (asset == byID.end())
            return;
        if (status == "Cooked" || status == "Imported")
        {
            std::error_code ec;
            auto path = fs::u8path(Source(asset->second).c_str());
            auto receipt = products / (id + ".state").c_str();
            Vector<uint8_t> bytes(GLOBAL_ALLOC);
            Writer{bytes}(uint64_t(fs::file_size(path, ec)),
                          int64_t(fs::last_write_time(path, ec).time_since_epoch().count()), asset->second.mipmaps,
                          status);
            if (!ec && !std::ranges::equal(Read(receipt), bytes))
                Store(receipt, bytes);
        }
        statuses[id] = std::move(status);
    }
    bool ProjectLibrary::SetMipmaps(ProjectAsset asset, bool value, String& error)
    {
        std::lock_guard lock(mutex);
        auto found = byID.find(asset.id);
        if (found == byID.end() || found->second.type != AssetType::Texture)
            return Fail(error, "Select an indexed texture to change its mipmaps.");
        auto path = fs::u8path(Source(found->second).c_str());
        path += ".meta";
        if (!Meta(path, asset.id, value, false))
            return Fail(error, Format("Could not write {}.", Text(path)));
        found->second.mipmaps = value;
        return true;
    }
    bool ProjectLibrary::Import(char const* source, ProjectAsset& asset, String& error)
    {
        std::error_code ec;
        auto input = fs::canonical(fs::u8path(source), ec);
        if (ec)
            return Fail(error, Format("Could not read {}: {}", source, ec.message()));
        auto type = Type(input);
        if (!type)
            return Fail(error, "Unsupported project asset type.");
        if (!Inside(sources, input))
        {
            Vector<String> dependencies(GLOBAL_ALLOC);
            if (*type == AssetType::Model && !Asset::GltfDependencies(source, dependencies, error))
                return false;
            auto parent = input.parent_path();
            Vector<fs::path> files({input}, GLOBAL_ALLOC);
            for (auto& uri : dependencies)
            {
                auto relative = fs::u8path(uri.c_str());
                if (relative.is_absolute() || relative.has_root_name())
                    return Fail(error, "Expected a relative glTF dependency.");
                auto file = fs::canonical(input.parent_path() / relative, ec);
                if (ec)
                    return Fail(error, Format("Could not read dependency {}: {}", uri, ec.message()));
                files.push_back(file);
                while (!Inside(parent, file))
                {
                    if (parent == parent.root_path())
                        return Fail(error, "glTF dependency is on another volume.");
                    parent = parent.parent_path();
                }
            }
            auto dest = *type == AssetType::Model ? sources / input.stem() : sources;
            auto destination = [&](fs::path const& f) { return dest / f.lexically_relative(parent); };
            for (auto const& f : files)
            {
                auto to = destination(f);
                if (!Inside(sources, to))
                    return Fail(error, "Asset destination is outside the source folder.");
                if (fs::exists(to, ec) && !std::ranges::equal(Read(to), Read(f)))
                    return Fail(error, Format("A different source already exists at {}.", Text(to)));
            }
            Vector<fs::path> copied(GLOBAL_ALLOC);
            for (auto const& f : files)
            {
                auto to = destination(f);
                fs::create_directories(to.parent_path(), ec);
                if (!ec && fs::copy_file(f, to, fs::copy_options::skip_existing, ec))
                    copied.push_back(to);
                if (ec)
                {
                    for (auto const& created : copied)
                    {
                        std::error_code ignored;
                        if (Inside(sources, created))
                            fs::remove(created, ignored);
                    }
                    return Fail(error, Format("Could not copy {}: {}", Text(f), ec.message()));
                }
            }
            input = destination(input);
        }
        if (!Scan(error))
            return false;
        auto registered = At(input);
        if (!registered)
            return Fail(error, "Imported source is missing from the asset index.");
        asset = *registered;
        return true;
    }

    bool ProjectLibrary::InstallScript(String const& name, String const& source, ProjectAsset& asset, String& error,
                                       bool preserveSource)
    {
        return InstallSource(name, {reinterpret_cast<uint8_t const*>(source.data()), source.size()}, AssetType::Script,
                             asset, error, preserveSource);
    }

    bool ProjectLibrary::InstallSource(String const& name, Span<const uint8_t> bytes, AssetType type,
                                       ProjectAsset& asset, String& error, bool preserveSource)
    {
        auto leaf = fs::u8path(name.c_str());
        if (leaf != leaf.filename() || Type(leaf) != type)
            return Fail(error, "Invalid embedded asset name.");
        auto file = sources / (type == AssetType::Audio ? "Audio" : "Scripts") / leaf;
        if (!Inside(sources, file))
            return Fail(error, "Asset path is outside Assets.");
        std::error_code ec;
        fs::create_directories(file.parent_path(), ec);
        if (ec)
            return Fail(error, Format("Could not create asset folder: {}", ec.message()));
        for (int attempt = 0; attempt < 2; ++attempt)
        {
            if (!Inside(sources, file))
                return Fail(error, "Invalid asset destination.");
            auto indexed = At(file);
            if (indexed && fs::is_regular_file(file, ec))
                asset = *indexed;
            else if (!Publish(file, bytes, true) || !Import(Text(file).c_str(), asset, error))
                return Fail(error, Format("Could not install {}.", Text(file)));
            if (!preserveSource)
                return true;
            if (std::ranges::equal(Read(file), bytes))
                return true;
            file = file.parent_path() /
                fs::u8path(Format("{}-{}{}", Text(leaf.stem()), Hash(bytes), Text(leaf.extension())).c_str());
        }
        return Fail(error, Format("Existing file conflicts with embedded {}.", name));
    }

    bool ProjectLibrary::ReadAudio(String const& id, String& name, AssetBytes& bytes, String& error) const
    {
        auto asset = Find(id);
        if (!asset || asset->type != AssetType::Audio)
            return Fail(error, Format("Missing WAV asset {}.", id));
        auto path = fs::u8path(Source(*asset).c_str());
        if (!Inside(sources, path))
            return Fail(error, "WAV path is outside Assets.");
        name = asset->path;
        bytes = Read(path);
        return !bytes.empty() || Fail(error, Format("Cannot read WAV {}.", name));
    }

    bool ProjectLibrary::ValidateAudio(String const& id, String& error) const
    {
        String name;
        AssetBytes bytes;
        return ReadAudio(id, name, bytes, error) && Wave{}.Decode(bytes, name, error);
    }

    String ScriptModule::Name() const
    {
        constexpr StringView prefix = "Modules/";
        if (!path.starts_with(prefix) || !path.ends_with(".lua"))
            return {};
        String name = path.substr(prefix.size(), path.size() - prefix.size() - 4);
        bool first = true;
        for (char& c : name)
        {
            if (c == '/' && !first)
            {
                c = '.';
                first = true;
            }
            else if (c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                     (!first && c >= '0' && c <= '9'))
                first = false;
            else
                return {};
        }
        if (first || name == "foundation" || name == "math" || name == "table" || name == "string" ||
            name == "utf8" || name == "package" || name == "_G")
            return {};
        return name;
    }

    bool ProjectLibrary::ReadModules(Vector<ScriptModule>& modules, String& error) const
    {
        auto assets = Entries();
        modules.clear();
        for (auto const& asset : *assets)
        {
            if (asset.type != AssetType::Script || !asset.path.starts_with("Modules/"))
                continue;
            auto& module = modules.emplace_back();
            if (!ReadScript(asset.id, module.path, module.source, error))
                return false;
            if (module.Name().empty())
                return Fail(error, Format("Invalid or reserved Lua module path '{}'.", module.path));
        }
        return true;
    }

    bool ProjectLibrary::ImportEmbeddedAssets(SceneData& scene, String& error)
    {
        // Renaming a module would break every require that refers to it. Never replace a different source.
        for (auto const& module : scene.modules)
        {
            if (module.Name().empty())
                return Fail(error, Format("Invalid or reserved Lua module path '{}'.", module.path));
            auto file = sources / fs::u8path(module.path.c_str());
            if (!Inside(sources, file))
                return Fail(error, "Module path is outside Assets.");
            std::error_code ec;
            fs::create_directories(file.parent_path(), ec);
            Span<const uint8_t> bytes{reinterpret_cast<uint8_t const*>(module.source.data()), module.source.size()};
            if (ec || !Inside(sources, file) || (!fs::exists(file, ec) && !Publish(file, bytes, true)) ||
                !fs::is_regular_file(file, ec) || !std::ranges::equal(Read(file), bytes))
                return Fail(error, Format("Could not install Lua module '{}' without a conflict.", module.path));
        }
        if (!scene.modules.empty() && !Scan(error))
            return false;
        scene.modules.clear();
        for (auto& c : scene.components)
        {
            if (c.type == "AudioPlayer" && !c.audioBytes.empty())
            {
                ProjectAsset asset;
                auto name = Text(fs::u8path(c.audioName.c_str()).filename());
                auto* clip = AudioClipField(c);
                if (!clip || !clip->text.empty())
                    return Fail(error, "Invalid embedded Audio Player.");
                if (!Wave{}.Decode(c.audioBytes, name, error) ||
                    !InstallSource(name, c.audioBytes, AssetType::Audio, asset, error, true))
                    return false;
                clip->text = asset.id;
                c.audioBytes.clear();
                c.audioName.clear();
            }
            if (c.type != "LuaBehaviour" || !c.scriptAsset.empty() || c.scriptName.empty())
                continue;
            auto name = Text(fs::u8path(c.scriptName.c_str()).filename());
            ProjectAsset asset;
            if (!InstallScript(name, c.scriptSource, asset, error, true))
                return false;
            c.scriptAsset = asset.id;
            c.scriptName = asset.path;
            c.scriptSource.clear();
        }
        return true;
    }

    bool ProjectLibrary::ReadScript(String const& id, String& name, String& source, String& error) const
    {
        auto asset = Find(id);
        if (!asset || asset->type != AssetType::Script)
            return Fail(error, Format("Missing Lua script asset {}.", id));
        auto path = fs::u8path(Source(*asset).c_str());
        if (!Inside(sources, path))
            return Fail(error, "Script path is outside Assets.");
        MappedInputStream file(Text(path));
        if (!file)
            return Fail(error, Format("Cannot read {}.", asset->path));
        source.assign(std::istreambuf_iterator<char>(file), {});
        name = asset->path;
        return !file.bad() || Fail(error, Format("Could not read {}.", name));
    }

    bool ProjectLibrary::ValidateScript(String const& id, String& error) const
    {
        String name, source;
        if (!ReadScript(id, name, source, error))
            return false;
        if (name.starts_with("Modules/") && ScriptModule{.path = name}.Name().empty())
            return Fail(error, Format("Invalid or reserved Lua module path '{}'.", name));
        UniquePtr<lua_State, decltype(&lua_close)> lua(luaL_newstate(), lua_close);
        if (!lua)
            return Fail(error, "Could not allocate Lua compiler.");
        if (luaL_loadbufferx(lua.get(), source.data(), source.size(), Format("@{}", name).c_str(), "t") != LUA_OK)
            return Fail(error, lua_tostring(lua.get(), -1));
        return true;
    }

    bool ProjectLibrary::CookAssets(String& error)
    {
        std::atomic_bool cancel{};
        auto cookTexture = [&](SceneTexture const& t)
        {
            return MaterialTexture(t, nullptr, &error) && error.empty();
        };
        auto assets = Entries();
        for (auto const& asset : *assets)
        {
            bool ok = true;
            if (asset.type == AssetType::Model)
            {
                SceneData model;
                if (!Model(asset, model, nullptr, cancel, error, false, nullptr, true))
                    return false;
                Map<Asset::Mesh const*, MeshUsage> usages(GLOBAL_ALLOC);
                for (auto const& mesh : model.meshes)
                {
                    auto& usage = usages[mesh.source.get()];
                    usage.revision = mesh.geometryRevision;
                    if (!mesh.Deformable())
                        usage.rigid = true;
                    else
                        usage.skinned = true;
                }
                for (auto const& [mesh, usage] : usages)
                    if (Geometry(*mesh, usage, &error).empty() || !error.empty())
                        return Fail(error, Format("Could not cook geometry in {}. {}", asset.path, error));
                for (auto& t : model.textures)
                {
                    if (!RefreshTexture(t, t.image->GetFormat() == RHIResourceFormat::R8G8B8A8Srgb, error, false, true) ||
                        !cookTexture(t))
                        return false;
                }
                if (model.environmentMap)
                {
                    FEnvironmentLighting lighting;
                    ok = Environment(*model.environmentMap, lighting, nullptr, &error, model.SunSettings());
                }
            }
            else if (asset.type == AssetType::Texture)
            {
                SceneTexture t{.assetID = asset.id};
                if (!RefreshTexture(t, true, error, false, true))
                    return false;
                ok = cookTexture(t);
            }
            else if (asset.type == AssetType::Environment)
            {
                auto image = EnvironmentSource(asset, false, &error);
                ok = image && error.empty();
                if (ok)
                {
                    FEnvironmentLighting lighting;
                    ok = Environment(*image, lighting, nullptr, &error, {EnvironmentSunMode::Auto});
                }
            }
            else if (asset.type == AssetType::Audio)
            {
                if (!ValidateAudio(asset.id, error))
                    return false;
            }
            else if (!ValidateScript(asset.id, error))
                return false;
            if (!ok)
                return Fail(error, Format("Could not cook {}. {}", asset.path, error));
            SetStatus(asset.id,
                      (asset.type == AssetType::Script || asset.type == AssetType::Audio) ? "Imported" : "Cooked");
        }
        return true;
    }

    FUUID ProjectLibrary::FileDigest(fs::path const& file, bool force, AssetBytes* generation)
    {
        std::error_code ec;
        const auto size = uint64_t(fs::file_size(file, ec));
        if (ec)
            return {};
        const auto time = int64_t(fs::last_write_time(file, ec).time_since_epoch().count());
        if (ec)
            return {};
        auto name = ID(FUUID::FromString(Text(file.lexically_relative(sources))));
        auto path = products / (name + ".stamp").c_str();
        auto stamp = Read(path);
        uint64_t oldSize{};
        int64_t oldTime{};
        FUUID digest;
        Reader r{stamp};
        r(oldSize, oldTime, digest);
        bool known = !force && r.Done() && size == oldSize && time == oldTime;
        if (known && !generation)
            return digest;
        auto bytes = Read(file);
        if (bytes.empty() || bytes.size() != size || fs::last_write_time(file, ec).time_since_epoch().count() != time ||
            ec)
            return {};
        if (generation)
            *generation = bytes;
        if (known)
            return digest;
        auto next = FUUID::FromBytes(bytes.data(), bytes.size());
        if (!r.Done() || oldTime != time || oldSize != size || digest != next)
        {
            Vector<uint8_t> updated(GLOBAL_ALLOC);
            Writer{updated}(size, time, next);
            Store(path, updated);
        }
        return next;
    }

    bool ProjectLibrary::Model(ProjectAsset const& source, SceneData& data, JobSystem* workers,
                               std::atomic_bool const& cancel, String& error, bool force, String const* selection,
                               bool requireCache)
    {
        std::lock_guard importing(importMutex);
        auto current = Find(source.id);
        if (!current || current->type != AssetType::Model)
            return Fail(error, "Model is missing from the asset index.");
        auto const& asset = *current;
        auto path = fs::u8path(Source(asset).c_str());
        Vector<uint8_t> key(GLOBAL_ALLOC);
        Writer writer{key};
        auto digest = FileDigest(path, force);
        if (digest.IsNil())
            return Fail(error, Format("Could not read {}.", asset.path));
        auto catalog = asset.catalog;
        if (!catalog || !catalog->hasNodeKeys || !catalog->hasWeightChannels || catalog->revision != ID(digest))
            catalog = ModelCatalog::Read(Source(asset).c_str(), ID(digest), catalog.get(), error);
        if (!catalog)
            return false;
        writer(asset.id, digest, uint32_t(12), templateVersion);
        for (auto const& part : catalog->parts)
            writer(part.id);
        auto index = products / (Hash(key) + ".deps").c_str();
        using Dependencies = Optional<Vector<String>>;
        auto manifest = GetProduct<Dependencies>(index, [](Reader& reader) -> Dependencies
        {
            Vector<String> dependencies(GLOBAL_ALLOC);
            reader.list(dependencies, [&](String& name) { reader(name); });
            return dependencies;
        }, [&](Writer& out, String& why) -> Dependencies
        {
            Vector<String> dependencies(GLOBAL_ALLOC);
            if (!Asset::GltfDependencies(Source(asset).c_str(), dependencies, why))
                return {};
            out.list(dependencies, [&](String const& name) { out(name); });
            return dependencies;
        });
        if (!manifest.value || (requireCache && !manifest.error.empty()))
            return Fail(error, std::move(manifest.error));
        Map<String, String> links(GLOBAL_ALLOC);
        for (auto const& rel : *manifest.value)
        {
            auto dep = path.parent_path() / fs::u8path(rel.c_str());
            if (!Inside(sources, dep))
            {
                error = Format("Dependency outside project sources: {}", rel);
                return false;
            }
            auto old = asset.dependencies.find(rel);
            auto item = old == asset.dependencies.end() ? Optional<ProjectAsset>{} : Find(old->second);
            if (!item)
                item = At(dep);
            if (item)
                links.emplace(rel, item->id);
            if (item && item->type == AssetType::Texture)
                writer(item->id); // Texture content is resolved separately from the editable model template.
            else
            {
                auto dependency = FileDigest(item ? fs::u8path(Source(*item).c_str()) : dep, force);
                if (dependency.IsNil())
                    return Fail(error, Format("Could not read dependency {}.", rel));
                writer(dependency);
            }
        }
        auto publish = [&]()
        {
            if (cancel)
                return Fail(error, "Import cancelled");
            if (links == asset.dependencies && catalog == asset.catalog)
                return true;
            auto meta = path;
            meta += ".meta";
            if (!Meta(meta, asset.id, asset.mipmaps, false, links, catalog.get()))
                return Fail(error, Format("Could not write {}.", Text(meta)));
            std::lock_guard lock(mutex);
            auto& updated = byID.at(asset.id);
            updated.dependencies = links;
            updated.catalog = catalog;
            RefreshListing();
            return true;
        };
        // Select against the exact catalog used to build this template, even if a second
        // reimport is queued before the first placement reaches the UI.
        auto finish = [&]() { return publish() && (!selection || Instantiate(*catalog, *selection, data, error)); };
        auto revision = Hash(key);
        auto snapshotPath = products / (revision + ".fndoc").c_str();
        ModelBuildLock modelLock(snapshotPath);
        if (cancel)
            return Fail(error, "Import cancelled");
        auto snapshot = Text(snapshotPath);
        std::error_code ec;
        if (fs::exists(snapshotPath, ec) && LoadModelTemplate(snapshot.c_str(), data, error))
            return finish();
        error.clear();
        Asset::FImportedScene imported;
        String imageError;
        std::mutex imageErrors;
        Asset::GltfImportContext images;
        for (auto const& part : catalog->parts)
        {
            if (part.type == PartType::Image)
                images.imageIDs.push_back(part.id);
            if (part.type == PartType::Mesh)
            {
                auto& slots = images.primitiveIDs.emplace_back(GLOBAL_ALLOC);
                for (auto index : part.members)
                {
                    if (index >= catalog->parts.size() || catalog->parts[index].type != PartType::Primitive)
                        return Fail(error, "Invalid primitive in model catalog.");
                    slots.push_back(Format("{}/{}", part.id, catalog->parts[index].id));
                }
            }
        }
        images.color = [&](SceneTexture& row, bool gamma)
        {
            String diagnostic;
            auto dependency = links.find(row.sourceURI);
            auto item = dependency == links.end() ? Optional<ProjectAsset>{} : Find(dependency->second);
            if (!item || item->type != AssetType::Texture)
                return false;
            row.assetID = dependency->second;
            if (RefreshTexture(row, gamma, diagnostic, force, requireCache))
                return true;
            std::lock_guard lock(imageErrors);
            if (imageError.empty())
                imageError = std::move(diagnostic);
            return true;
        };
        String environmentID;
        images.environment = [&](String const& uri, SharedPtr<FTexture>& image)
        {
            auto dependency = links.find(uri);
            auto item = dependency == links.end() ? Optional<ProjectAsset>{} : Find(dependency->second);
            if (!item || item->type != AssetType::Environment)
                return false;
            String diagnostic;
            image = EnvironmentSource(*item, force, &diagnostic);
            environmentID = item->id;
            if (!image || (requireCache && !diagnostic.empty()))
            {
                std::lock_guard lock(imageErrors);
                if (imageError.empty())
                    imageError = std::move(diagnostic);
            }
            return true;
        };
        if (!Asset::ImportGltf(Source(asset).c_str(), imported, error, &cancel, workers, &images))
            return false;
        if (!imageError.empty())
        {
            error = imageError;
            return false;
        }
        data.Adopt(std::move(imported));
        data.environmentAsset = std::move(environmentID);
        if (catalog->nodeKeys.size() > data.nodes.size())
            return Fail(error, "Invalid animation hierarchy in model catalog.");
        for (size_t i = 0; i < catalog->nodeKeys.size(); ++i)
        {
            auto& node = data.nodes[i];
            node.assetID = asset.id;
            node.sourceKey = catalog->nodeKeys[i];
        }
        for (size_t i = 0; i < data.clips.size(); ++i)
            if (auto* part = catalog->At(PartType::Clip, i))
            {
                auto& clip = data.clips[i];
                clip.name = part->name;
                clip.assetID = asset.id;
                clip.part = part->id;
            }
        for (auto& texture : data.textures)
            if (!texture.part.empty())
            {
                texture.assetID = asset.id;
                texture.sourceRevision = revision + "-" + texture.part;
            }
        for (auto& mesh : data.meshes)
        {
            mesh.assetID = asset.id;
            mesh.part = mesh.source->importPart;
            mesh.geometryRevision = MeshKey(*mesh.source);
        }
        DocumentImage image;
        uint64_t next = 1;
        CaptureDocument(data, next, image, allFields);
        String diagnostic;
        if (!SaveModelTemplate(snapshot.c_str(), image, diagnostic, true))
        {
            LOG(Editor, LogWarn, "Model template for {}. {}", asset.path, diagnostic);
            if (requireCache)
                return Fail(error, std::move(diagnostic));
        }
        return finish();
    }

    bool ProjectLibrary::UpdateModel(SceneData& scene, SceneData const& model, String const& id)
    {
        Map<String, Mesh const*> parts(GLOBAL_ALLOC);
        for (auto const& m : model.meshes)
            parts.emplace(m.part, &m);
        bool changed = false;
        for (auto& m : scene.meshes)
        {
            if (m.assetID != id)
                continue;
            auto found = parts.find(m.part);
            if (found == parts.end())
            {
                LOG(Editor, LogWarn, "Mesh part {} is missing or ambiguous after reimport. Keeping an embedded copy.", m.part);
                m.assetID.clear(); // Preserve removed primitives as embedded resources on the next save.
                changed = true;
                continue;
            }
            auto const& fresh = *found->second;
            if (m.geometryRevision != fresh.geometryRevision)
            {
                m.source = fresh.source;
                m.geometryRevision = fresh.geometryRevision;
                changed = true;
            }
        }
        // Older documents shared a rigid row between placements of a morph mesh.
        // Give each node a dynamic buffer, keeping the immutable deltas shared.
        Map<String, Node const*> originals(GLOBAL_ALLOC);
        for (auto const& node : model.nodes)
            if (!node.shapeKeys.empty())
                originals.emplace(node.sourceKey, &node);
        Set<int> updated(GLOBAL_ALLOC);
        for (auto& instance : scene.instances)
        {
            auto& m = scene.meshes[instance.mesh];
            if (m.assetID != id)
                continue;
            auto& node = scene.nodes[instance.node];
            if (m.source->targets.empty() && node.shapeKeys.empty())
                continue;
            if (updated.insert(instance.node).second)
            {
                auto it = originals.find(node.sourceKey);
                auto const& src = it == originals.end() ? model.nodes[parts.at(m.part)->node] : *it->second;
                auto keys = src.shapeKeys;
                for (auto& key : keys)
                {
                    auto previous = std::ranges::find(node.shapeKeys, key.name, &ShapeKey::name);
                    if (previous != node.shapeKeys.end() && previous->weight != previous->initial)
                        key.pose = key.weight = previous->weight;
                }
                if (!std::ranges::equal(keys, node.shapeKeys, [](auto& a, auto& b)
                    { return a.name == b.name && a.initial == b.initial; }))
                {
                    node.shapeKeys = std::move(keys);
                    changed = true;
                }
            }
            if (m.Deformable() && m.node != instance.node)
            {
                Mesh copy{.source = m.source, .node = instance.node, .skin = m.skin,
                          .assetID = m.assetID, .part = m.part, .geometryRevision = m.geometryRevision};
                instance.mesh = uint32_t(scene.meshes.size());
                scene.meshes.push_back(std::move(copy));
                changed = true;
            }
        }
        return RefreshClips(scene, model, id) || changed;
    }

    bool ProjectLibrary::RefreshTexture(SceneTexture& row, bool gamma, String& error, bool force, bool requireCache)
    {
        if (row.assetID.empty() || !row.part.empty())
            return true;
        auto asset = Find(row.assetID);
        if (!asset)
            return Fail(error, Format("Missing source asset {} for {}.", row.assetID, row.name));
        auto path = fs::u8path(Source(*asset).c_str());
        AssetBytes source;
        auto digest = FileDigest(path, force, &source);
        if (digest.IsNil())
            return Fail(error, Format("Could not read {}.", asset->path));
        auto key = ID(digest);
        if (!requireCache && row.image && row.sourceRevision == key)
            return true;
        auto decoded = products / (key + (gamma ? "-srgb.image" : "-linear.image")).c_str();
        struct Decoded
        {
            SharedPtr<FTexture> image;
            bool opaque{};
            explicit operator bool() const { return bool(image); }
        };
        auto result = GetProduct<Decoded>(decoded, [](Reader& reader)
        {
            Decoded value{ConstructShared<FTexture>(GLOBAL_ALLOC, GLOBAL_ALLOC)};
            reader(value.opaque);
            Image(reader, *value.image);
            return reader.Done() && value.image->IsValid() ? value : Decoded{};
        }, [&](Writer& writer, String& why) -> Decoded
        {
            Decoded value;
            value.image = Asset::DecodeColorTexture(source.Bytes(), gamma, value.opaque);
            if (!value.image)
            {
                why = Format("Could not decode texture {}.", asset->path);
                return {};
            }
            LOG(Editor, LogInfo, "Decoded project image {}", asset->path);
            writer(value.opaque);
            Image(writer, *value.image);
            return value;
        });
        if (!result.value || (requireCache && !result.error.empty()))
            return Fail(error, std::move(result.error));
        row.image = std::move(result.value.image);
        row.opaqueAlpha = result.value.opaque;
        row.sourceRevision = key;
        return true;
    }

    SharedPtr<const FTexture> ProjectLibrary::MaterialTexture(SceneTexture const& row, JobSystem* background,
                                                               String* error)
    {
        auto asset = Find(row.assetID);
        // Embedded/model images have no independently editable texture import settings.
        bool generate = !asset || asset->type != AssetType::Texture || asset->mipmaps;
        return Texture(row.image, generate, background, row.assetID, error, row.sourceRevision);
    }

    SharedPtr<const FTexture> ProjectLibrary::Texture(SharedPtr<const FTexture> source, bool mipmaps,
                                                      JobSystem* background, String const& id, String* cacheError,
                                                      StringView revision)
    {
        if (cacheError)
            cacheError->clear();
        auto fmt = source->GetFormat();
        if (fmt != RHIResourceFormat::R8G8B8A8Srgb && fmt != RHIResourceFormat::R8G8B8A8Unorm)
            return source;
        auto identity = revision.empty() ? ImageKey(*source)
                                         : Hash({reinterpret_cast<const uint8_t*>(revision.data()), revision.size()});
        auto key = Format("{}-{}-{}", identity, uint32_t(fmt), mipmaps ? "mips-v2" : "base-v2");
        auto file = products / (key + ".bc7").c_str();
        auto decode = [](Reader& reader) -> SharedPtr<FTexture>
        {
            auto t = ConstructShared<FTexture>(GLOBAL_ALLOC, GLOBAL_ALLOC);
            Image(reader, *t);
            return reader.Done() && t->IsValid() ? t : nullptr;
        };
        // Streamable chains need a mapped product before GPUScene can register them.
        // The import worker can reuse or build that product on the first open.
        bool streamable = source->GetViewDimension() == RHITextureDimension::E2D &&
                          std::max(source->GetWidth(), source->GetHeight()) > GPUScene::kMaterialMipTailExtent &&
                          (mipmaps || source->GetNumMips() > 1);
        if (streamable) background = nullptr;
        if (background)
        {
            auto bytes = Read(file);
            Reader reader{.bytes = bytes.Bytes(), .backing = bytes};
            if (!bytes.empty())
                if (auto t = decode(reader))
                {
                    SetStatus(id, "Cooked");
                    return t;
                }
        }
        auto withMips = [mipmaps](SharedPtr<const FTexture> image) -> SharedPtr<const FTexture>
        {
            if (!mipmaps || image->GetNumMips() != 1)
                return image;
            auto mipped = ConstructShared<FTexture>(GLOBAL_ALLOC, *image);
            mipped->GenerateMips();
            return mipped;
        };
        if (background)
            source = withMips(source); // The editor can upload the uncompressed mip chain immediately.
        auto bake = [source, file, decode, withMips]
        {
            return GetProduct<SharedPtr<FTexture>>(file, decode, [&](Writer& writer, String&)
            {
                auto t = ConstructShared<FTexture>(GLOBAL_ALLOC, withMips(source)->EncodeBC7());
                Image(writer, *t);
                return t;
            });
        };
        if (!background)
        {
            auto result = bake();
            if (cacheError)
                *cacheError = result.error;
            SetStatus(id, result.error.empty() ? "Cooked" : "Cache write failed");
            if (streamable && result.value && !result.value->bytes.Backing())
                return {};
            return result.value;
        }
        {
            std::lock_guard lock(mutex);
            auto [it, inserted] = pending.try_emplace(key, GLOBAL_ALLOC);
            if (!id.empty() && std::ranges::find(it->second, id) == it->second.end())
                it->second.push_back(id);
            if (!id.empty())
                statuses[id] = "Cooking BC7";
            if (!inserted)
                return source;
        }
        background->CreateJob("Cook project texture",
                              [self = shared_from_this(), bake, key]
                              {
                                  auto result = bake();
                                  String status = result.error.empty() ? "Cooked" : "Cache write failed";
                                  Vector<String> ids(GLOBAL_ALLOC);
                                  {
                                      std::lock_guard lock(self->mutex);
                                      ids = std::move(self->pending.at(key));
                                      self->pending.erase(key);
                                  }
                                  for (auto const& id : ids)
                                      self->SetStatus(id, status);
                              });
        return source;
    }

    AssetBytes ProjectLibrary::Geometry(Asset::Mesh const& mesh, MeshUsage usage, String* cacheError,
                                        StringView name)
    {
        auto identity = ValidID(usage.revision) ? usage.revision : MeshKey(mesh);
        auto key = usage.lightmap ? Format("{}-{}{}-sn16-apv-lm.mesh", identity, int(usage.rigid), int(usage.skinned))
                                  : Format("{}-{}{}-sn16-apv.mesh", identity, int(usage.rigid), int(usage.skinned));
        auto path = products / key.c_str();
        auto result = ActiveBakes<AssetBytes>::Run(path, [&]
        {
            std::error_code ec;
            if (fs::is_regular_file(path, ec))
            {
                auto mapped = Read(path);
                if (mapped.empty())
                    return BakeResult<AssetBytes>{{}, Format("Cannot map mesh {}.", key)};
                return BakeResult<AssetBytes>{std::move(mapped)};
            }
            BakeResult<AssetBytes> baked;
            Vector<uint8_t> generated(GLOBAL_ALLOC);
            Writer writer{generated};
            if (!WriteCookedGeometry(writer, mesh, usage))
                return BakeResult<AssetBytes>{{}, Format("Could not encode mesh {}.", key)};
            if (Store(path, generated, [&] { return fs::is_regular_file(path, ec); }, &baked.error))
            {
                baked.value = Read(path);
                if (baked.value.empty())
                    baked.error = Format("Cannot map published mesh {}.", key);
            }
            else
            {
                LOG(Editor, LogWarn, "Baked mesh '{}'. {}", name.empty() ? StringView(key) : name, baked.error);
                baked.value = AssetBytes::FromOwned(std::move(generated));
            }
            return baked;
        });
        if (cacheError)
            *cacheError = std::move(result.error);
        return std::move(result.value);
    }

    SharedPtr<FTexture> ProjectLibrary::EnvironmentSource(ProjectAsset const& asset, bool force, String* cacheError)
    {
        auto source = fs::u8path(Source(asset).c_str());
        AssetBytes bytes;
        auto digest = FileDigest(source, force, &bytes);
        if (digest.IsNil())
        {
            if (cacheError)
                *cacheError = Format("Could not read {}.", asset.path);
            return {};
        }
        auto path = products / (ID(digest) + ".hdrimage").c_str();
        auto result = GetProduct<SharedPtr<FTexture>>(path, [](Reader& reader)
        {
            auto t = ConstructShared<FTexture>(GLOBAL_ALLOC, GLOBAL_ALLOC);
            Image(reader, *t);
            return reader.Done() && t->IsValid() ? t : nullptr;
        }, [&](Writer& writer, String& why) -> SharedPtr<FTexture>
        {
            auto t = Asset::DecodeEnvironmentMap(bytes.Bytes());
            if (!t)
            {
                why = Format("Could not decode environment map {}.", asset.path);
                return {};
            }
            Image(writer, *t);
            return t;
        });
        if (cacheError)
            *cacheError = std::move(result.error);
        return result.value;
    }

    bool ProjectLibrary::Environment(FTexture const& image, FEnvironmentLighting& out, JobSystem* workers,
                                     String* cacheError, FEnvironmentSunSettings sun, FEnvironmentProducts requested)
    {
        // The panorama and distribution never depend on the split, azimuth, tint or exposure.
        auto key = ImageKey(image);
        String diagnostic;
        auto product = [&](String suffix, auto transfer, auto valid, auto prepare)
        {
            auto path = products / (key + suffix + ".lighting").c_str();
            auto result = GetProduct<Optional<FEnvironmentLighting>>(path, [&](Reader& reader)
                -> Optional<FEnvironmentLighting>
            {
                FEnvironmentLighting lighting;
                transfer(reader, lighting);
                if (reader.Done() && valid(lighting))
                    return lighting;
                return {};
            }, [&](Writer& writer, String&)
            {
                FEnvironmentLighting lighting;
                prepare(lighting);
                transfer(writer, lighting);
                return lighting;
            });
            if (!result.error.empty())
                diagnostic = result.error;
            if (cacheError)
                *cacheError = diagnostic;
            return std::move(result.value);
        };
        auto packed = [](FTexture const& t, RHITextureDimension dim)
        {
            return t.IsValid() && t.GetFormat() == RHIResourceFormat::E5B9G9R9Ufloat && t.GetViewDimension() == dim;
        };
        auto base = product(".panorama-v2", [](auto& a, auto& l)
        {
            a(l.radianceScale, l.averageRadiance, l.averageColor);
            Image(a, l.panorama);
        }, [&](auto const& l)
        {
            return packed(l.panorama, RHITextureDimension::E2D) && l.radianceScale >= 1 &&
                   std::isfinite(l.radianceScale);
        }, [&](auto& l) { PrepareEnvironmentPanorama(image, l, workers, GLOBAL_ALLOC); });
        if (!base)
            return false;
        if (requested.sampling)
        {
            auto pt = product(".cdf-v1", [](auto& a, auto& l)
            {
                Image(a, l.marginal);
                Image(a, l.conditional);
            }, [](auto const& l) { return l.marginal.IsValid() && l.conditional.IsValid(); },
                [&](auto& l) { PrepareEnvironmentSampling(image, l, workers, GLOBAL_ALLOC); });
            if (!pt)
                return false;
            base->marginal = std::move(pt->marginal);
            base->conditional = std::move(pt->conditional);
        }
        if (requested.raster)
        {
            auto suffix = Format(".ibl-v2-{}-{}", uint32_t(sun.mode),
                                 sun.mode == EnvironmentSunMode::Manual ? std::bit_cast<uint32_t>(sun.threshold) : 0u);
            auto ibl = product(suffix, [](auto& a, auto& l)
            {
                a(l.sun, l.sh, l.skyAverageRadiance);
                Image(a, l.specular);
                if (l.sun.diameter > 0)
                    Image(a, l.sky);
            }, [&](auto const& l)
            {
                return packed(l.specular, RHITextureDimension::ECube) &&
                       (l.sun.diameter == 0 || packed(l.sky, RHITextureDimension::E2D));
            }, [&](auto& l)
            {
                l.radianceScale = base->radianceScale;
                l.averageRadiance = base->averageRadiance;
                l.averageColor = base->averageColor;
                PrepareEnvironmentRaster(image, l, workers, GLOBAL_ALLOC, sun);
            });
            if (!ibl)
                return false;
            base->sky = std::move(ibl->sky);
            base->sun = ibl->sun;
            base->sh = ibl->sh;
            base->skyAverageRadiance = ibl->skyAverageRadiance;
            base->specular = std::move(ibl->specular);
        }
        out = std::move(*base);
        return diagnostic.empty();
    }
} // namespace Editor
