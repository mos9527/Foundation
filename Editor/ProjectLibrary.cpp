#include "Wave.hpp"
#include <Asset/Importer/Gltf.hpp>
#include <SDL3/SDL.h>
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
        String ID(FUUID uuid)
        {
            char text[40];
            return uuid.Format(text, sizeof(text));
        }
        String Hash(Span<const uint8_t> bytes) { return ID(FUUID::FromBytes(bytes.data(), bytes.size())); }
        std::vector<uint8_t> Read(fs::path const& path)
        {
            std::ifstream in(path, std::ios::binary | std::ios::ate);
            if (!in || in.tellg() <= 0)
                return {};
            std::vector<uint8_t> bytes(static_cast<size_t>(in.tellg()));
            in.seekg(0);
            if (!in.read(reinterpret_cast<char*>(bytes.data()), bytes.size()))
                return {};
            return bytes;
        }
        bool Publish(fs::path const& path, Span<const uint8_t> bytes, bool newOnly = false)
        {
            auto tmp = path;
            tmp += "." + std::string(ID(FUUID::Generate()).c_str()) + ".tmp";
            std::ofstream out(tmp, std::ios::binary);
            out.write(reinterpret_cast<char const*>(bytes.data()), bytes.size());
            out.close();
            std::error_code ec;
            if (out && newOnly)
            {
                fs::create_hard_link(tmp, path, ec);
                if (ec && ec != std::errc::file_exists)
                    fs::copy_file(tmp, path, fs::copy_options::none, ec);
            }
            if (out && !newOnly &&
                SDL_RenamePath(ProjectLibrary::Text(tmp).c_str(), ProjectLibrary::Text(path).c_str()))
                return true;
            std::error_code ignored;
            fs::remove(tmp, ignored);
            if (out && newOnly && (!ec || ec == std::errc::file_exists))
                return true;
            LOG(Editor, LogWarn, "Could not publish {}", ProjectLibrary::Text(path));
            return false;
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
        std::optional<AssetType> Type(fs::path const& path)
        {
            auto ext = path.extension().string();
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
        bool ValidID(std::string const& id)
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
                  std::map<String, String> const& deps = {}, ModelCatalog const* catalog = nullptr)
        {
            auto text = Format("id {}\nmipmaps {}\n", id, int(mips));
            for (auto const& [uri, target] : deps)
            {
                std::ostringstream line;
                line << "dependency " << std::quoted(uri.c_str()) << ' ' << target.c_str() << '\n';
                text += line.str().c_str();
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
        // Validate the complete product before passing its bytes to any resource decoder.
        std::vector<uint8_t> Product(fs::path const& path)
        {
            auto bytes = Read(path);
            if (bytes.size() <= sizeof(FUUID))
                return {};
            FUUID expected;
            std::memcpy(&expected, bytes.data() + bytes.size() - sizeof(expected), sizeof(expected));
            bytes.resize(bytes.size() - sizeof(expected));
            if (FUUID::FromBytes(bytes.data(), bytes.size()) != expected)
                return {};
            return bytes;
        }
        bool Store(fs::path const& path, std::vector<uint8_t>& bytes)
        {
            auto digest = FUUID::FromBytes(bytes.data(), bytes.size());
            Writer{bytes}(digest);
            bool ok = Publish(path, bytes);
            bytes.resize(bytes.size() - sizeof(digest));
            return ok;
        }
        String ImageKey(FTexture const& image)
        {
            std::vector<uint8_t> key;
            Writer{key}(image.header, image.header10, FUUID::FromBytes(image.bytes.data(), image.bytes.size()));
            return Hash(key);
        }
        String MeshKey(Asset::Mesh const& mesh)
        {
            std::vector<uint8_t> bytes;
            Writer key{bytes};
            auto add = [&](auto const& values)
            { key(FUUID::FromBytes(values.data(), values.size() * sizeof(values[0]))); };
            add(mesh.vertices);
            add(mesh.indices);
            add(mesh.weights);
            add(mesh.joints);
            if (mesh.curve)
            {
                key(mesh.curve->bounds);
                add(mesh.curve->leaves);
            }
            return Hash(bytes);
        }
    } // namespace

    String ProjectLibrary::Text(fs::path const& path)
    {
        auto s = path.generic_u8string();
        return {reinterpret_cast<char const*>(s.data()), s.size()};
    }

    ProjectChoice ResolveProject(char const* input, String& document, String& error)
    {
        error.clear();
        document.clear();
        std::error_code ec;
        auto root = fs::canonical(fs::u8path(input), ec);
        if (!ec && fs::is_regular_file(root, ec) && IsDocumentPath(input))
        {
            document = ProjectLibrary::Text(root);
            return ProjectChoice::Ready;
        }
        if (ec || !fs::is_directory(root, ec))
        {
            error = Format("Choose an existing project folder or .fndoc file. Could not open {}.", input);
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

    std::shared_ptr<ProjectLibrary> ProjectLibrary::Open(char const* document, String const& folder, bool create,
                                                         String& error)
    {
        std::error_code ec;
        auto lib = std::make_shared<ProjectLibrary>();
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
        lib->products = cache / "PCVK-v1";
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
        std::map<String, ProjectAsset> ids;
        std::map<String, String> paths;
        std::map<String, String> states;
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
            if (!fs::exists(meta, ec) && !Meta(meta, ID(FUUID::Generate()), false, true))
                return Fail(error, Format("Could not create {}.", Text(meta)));
            std::ifstream in(meta);
            std::string field, id, mipField;
            int mips{};
            if (!(in >> field >> id >> mipField >> mips) || field != "id" || !ValidID(id) || mipField != "mipmaps" ||
                (mips != 0 && mips != 1))
                return Fail(error, Format("Invalid asset metadata: {}", Text(meta)));
            auto rel = Text(path.lexically_relative(sources));
            ProjectAsset asset{id.c_str(), rel, *type, bool(mips)};
            while (in >> field)
            {
                if (field == "catalog" && *type == AssetType::Model && !asset.catalog)
                {
                    std::string json;
                    std::getline(in, json);
                    asset.catalog = ModelCatalog::Decode(json);
                    if (!asset.catalog)
                        return Fail(error, Format("Invalid model catalog in {}", Text(meta)));
                    continue;
                }
                std::string uri, target;
                if (field != "dependency" || !(in >> std::quoted(uri) >> target) || !ValidID(target))
                    return Fail(error, Format("Invalid dependency in {}", Text(meta)));
                asset.dependencies.emplace(uri.c_str(), target.c_str());
            }
            in.close();
            if (*type == AssetType::Model && (!asset.catalog || !asset.catalog->hasNodeKeys))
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
            auto receipt = Product(products / (id + ".state"));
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
        auto sorted = std::make_shared<std::vector<ProjectAsset>>();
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
    std::optional<ProjectAsset> ProjectLibrary::Find(String const& id) const
    {
        std::lock_guard lock(mutex);
        auto it = byID.find(id);
        if (it == byID.end())
            return {};
        return it->second;
    }
    std::optional<ProjectAsset> ProjectLibrary::At(fs::path const& path) const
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
            auto receipt = products / (std::string(id.c_str()) + ".state");
            std::vector<uint8_t> bytes;
            Writer{bytes}(uint64_t(fs::file_size(path, ec)),
                          int64_t(fs::last_write_time(path, ec).time_since_epoch().count()), asset->second.mipmaps,
                          status);
            if (!ec && Product(receipt) != bytes)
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
            std::vector<String> dependencies;
            if (*type == AssetType::Model && !Asset::GltfDependencies(source, dependencies, error))
                return false;
            auto parent = input.parent_path();
            std::vector<fs::path> files{input};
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
                if (fs::exists(to, ec) && Read(to) != Read(f))
                    return Fail(error, Format("A different source already exists at {}.", Text(to)));
            }
            std::vector<fs::path> copied;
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

    bool ProjectLibrary::ReadAudio(String const& id, String& name, std::vector<uint8_t>& bytes, String& error) const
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
        std::vector<uint8_t> bytes;
        return ReadAudio(id, name, bytes, error) && Wave{}.Decode(bytes, name, error);
    }

    bool ProjectLibrary::ImportEmbeddedAssets(std::vector<ScriptComponent>& components, String& error)
    {
        for (auto& c : components)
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
        std::ifstream file(path, std::ios::binary);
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
        std::unique_ptr<lua_State, decltype(&lua_close)> lua(luaL_newstate(), lua_close);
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
            auto asset = Find(t.assetID);
            return bool(Texture(t.image, asset && asset->mipmaps, nullptr, t.assetID));
        };
        auto assets = Entries();
        for (auto const& asset : *assets)
        {
            bool ok = true;
            if (asset.type == AssetType::Model)
            {
                SceneData model;
                if (!Model(asset, model, nullptr, cancel, error))
                    return false;
                std::map<Asset::Mesh const*, MeshUsage> usages;
                for (auto const& mesh : model.meshes)
                {
                    auto& usage = usages[mesh.source.get()];
                    if (mesh.skin < 0)
                        usage.rigid = true;
                    else
                        usage.skinned = true;
                }
                for (auto const& [mesh, usage] : usages)
                    ok &= !Geometry(*mesh, usage).empty();
                for (auto& t : model.textures)
                {
                    if (!RefreshTexture(t, t.image->GetFormat() == RHIResourceFormat::R8G8B8A8Srgb, error))
                        return false;
                    ok &= cookTexture(t);
                }
                if (model.environmentMap)
                {
                    FEnvironmentLighting lighting;
                    ok &= Environment(*model.environmentMap, lighting, nullptr);
                }
            }
            else if (asset.type == AssetType::Texture)
            {
                SceneTexture t{.assetID = asset.id};
                if (!RefreshTexture(t, true, error))
                    return false;
                ok = cookTexture(t);
            }
            else if (asset.type == AssetType::Environment)
            {
                auto image = EnvironmentSource(asset, false);
                ok = bool(image);
                if (image)
                {
                    FEnvironmentLighting lighting;
                    ok &= Environment(*image, lighting, nullptr);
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
                return Fail(error, Format("Could not cook {}.", asset.path));
            SetStatus(asset.id,
                      (asset.type == AssetType::Script || asset.type == AssetType::Audio) ? "Imported" : "Cooked");
        }
        return true;
    }

    FUUID ProjectLibrary::FileDigest(fs::path const& file, bool force)
    {
        std::error_code ec;
        const auto size = uint64_t(fs::file_size(file, ec));
        if (ec)
            return {};
        const auto time = int64_t(fs::last_write_time(file, ec).time_since_epoch().count());
        if (ec)
            return {};
        std::string name(ID(FUUID::FromString(Text(file.lexically_relative(sources)))).c_str());
        auto path = products / (name + ".stamp");
        auto stamp = Product(path);
        uint64_t oldSize{};
        int64_t oldTime{};
        FUUID digest;
        Reader r{stamp};
        r(oldSize, oldTime, digest);
        if (!force && r.Done() && size == oldSize && time == oldTime)
            return digest;
        auto bytes = Read(file);
        if (bytes.empty() || bytes.size() != size || fs::last_write_time(file, ec).time_since_epoch().count() != time ||
            ec)
            return {};
        auto next = FUUID::FromBytes(bytes.data(), bytes.size());
        if (!r.Done() || oldTime != time || oldSize != size || digest != next)
        {
            stamp.clear();
            Writer{stamp}(size, time, next);
            Store(path, stamp);
        }
        return next;
    }

    bool ProjectLibrary::Model(ProjectAsset const& source, SceneData& data, JobSystem* workers,
                               std::atomic_bool const& cancel, String& error, bool force, String const* selection)
    {
        std::lock_guard importing(importMutex);
        auto current = Find(source.id);
        if (!current || current->type != AssetType::Model)
            return Fail(error, "Model is missing from the asset index.");
        auto const& asset = *current;
        auto path = fs::u8path(Source(asset).c_str());
        std::vector<uint8_t> key;
        Writer writer{key};
        auto digest = FileDigest(path, force);
        if (digest.IsNil())
            return Fail(error, Format("Could not read {}.", asset.path));
        auto catalog = asset.catalog;
        if (!catalog || !catalog->hasNodeKeys || catalog->revision != ID(digest))
            catalog = ModelCatalog::Read(Source(asset).c_str(), ID(digest), catalog.get(), error);
        if (!catalog)
            return false;
        writer(asset.id, digest, uint32_t(5)); // Includes source hierarchy provenance and clip IDs.
        for (auto const& part : catalog->parts)
            writer(part.id);
        auto index = products / (std::string(Hash(key).c_str()) + ".deps");
        std::vector<String> dependencies;
        auto manifest = Product(index);
        Reader reader{manifest};
        reader.list(dependencies, [&](String& name) { reader(name); });
        if (!reader.Done())
        {
            dependencies.clear();
            if (!Asset::GltfDependencies(Source(asset).c_str(), dependencies, error))
                return false;
            manifest.clear();
            Writer out{manifest};
            out.list(dependencies, [&](String const& name) { out(name); });
            Store(index, manifest);
        }
        std::map<String, String> links;
        for (auto const& rel : dependencies)
        {
            auto dep = path.parent_path() / fs::u8path(rel.c_str());
            if (!Inside(sources, dep))
            {
                error = Format("Dependency outside project sources: {}", rel);
                return false;
            }
            auto old = asset.dependencies.find(rel);
            auto item = old == asset.dependencies.end() ? std::nullopt : Find(old->second);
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
        auto snapshot = Text(products / (std::string(revision.c_str()) + ".fndoc"));
        std::error_code ec;
        if (fs::exists(fs::u8path(snapshot.c_str()), ec) && LoadModelTemplate(snapshot.c_str(), data, error))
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
                auto& slots = images.primitiveIDs.emplace_back();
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
            auto item = dependency == links.end() ? std::nullopt : Find(dependency->second);
            if (!item || item->type != AssetType::Texture)
                return false;
            row.assetID = dependency->second;
            if (RefreshTexture(row, gamma, diagnostic, force))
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
            auto item = dependency == links.end() ? std::nullopt : Find(dependency->second);
            if (!item || item->type != AssetType::Environment)
                return false;
            image = EnvironmentSource(*item, force);
            environmentID = item->id;
            if (!image)
                imageError = Format("Could not decode environment {}.", item->path);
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
            node.sourceKey = catalog->nodeKeys[i].c_str();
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
                texture.sourceRevision = ImageKey(*texture.image);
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
        return SaveModelTemplate(snapshot.c_str(), image, error) && finish();
    }

    bool ProjectLibrary::UpdateModel(SceneData& scene, SceneData const& model, String const& id)
    {
        std::map<String, Mesh const*> parts;
        for (auto const& m : model.meshes)
            parts.emplace(m.part, &m);
        bool changed = RefreshClips(scene, model, id);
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
        return changed;
    }

    bool ProjectLibrary::RefreshTexture(SceneTexture& row, bool gamma, String& error, bool force)
    {
        if (row.assetID.empty() || !row.part.empty())
            return true;
        auto asset = Find(row.assetID);
        if (!asset)
        {
            error = Format("Missing source asset {} for {}.", row.assetID, row.name);
            return false;
        }
        auto path = fs::u8path(Source(*asset).c_str());
        auto digest = FileDigest(path, force);
        if (digest.IsNil())
            return Fail(error, Format("Could not read {}.", asset->path));
        auto key = ID(digest);
        if (row.image && row.sourceRevision == key)
            return true;
        auto decoded = products / (std::string(key.c_str()) + (gamma ? "-srgb.image" : "-linear.image"));
        auto packed = Product(decoded);
        if (!packed.empty())
        {
            Reader r{packed};
            auto t = std::make_shared<FTexture>(GLOBAL_ALLOC);
            r(row.opaqueAlpha);
            Image(r, *t);
            if (r.Done() && t->IsValid())
            {
                row.image = std::move(t);
                row.sourceRevision = key;
                return true;
            }
        }
        auto bytes = Read(path);
        if (bytes.empty() || key != Hash(bytes))
        {
            error = Format("Could not read consistent texture {}.", asset->path);
            return false;
        }
        row.image = Asset::DecodeColorTexture(bytes, gamma, row.opaqueAlpha);
        if (!row.image)
        {
            error = Format("Could not decode texture {}.", asset->path);
            return false;
        }
        LOG(Editor, LogInfo, "Decoded project image {}", asset->path);
        packed.clear();
        Writer writer{packed};
        writer(row.opaqueAlpha);
        Image(writer, *row.image);
        Store(decoded, packed);
        row.sourceRevision = key;
        return true;
    }

    SharedPtr<const FTexture> ProjectLibrary::Texture(SharedPtr<const FTexture> source, bool mipmaps,
                                                      JobSystem* background, String const& id)
    {
        auto fmt = source->GetFormat();
        if (fmt != RHIResourceFormat::R8G8B8A8Srgb && fmt != RHIResourceFormat::R8G8B8A8Unorm)
            return source;
        // BC7 v2 preserves full coverage in opaque mode 6 blocks.
        auto key = ImageKey(*source) + (mipmaps ? "-mips-v2" : "-base-v2");
        if (!background)
        {
            std::unique_lock lock(mutex);
            completed.wait(lock, [&] { return !pending.contains(key); });
        }
        auto file = products / (std::string(key.c_str()) + ".bc7");
        auto bytes = Product(file);
        if (!bytes.empty())
        {
            auto t = std::make_shared<FTexture>(GLOBAL_ALLOC);
            Reader r{bytes};
            Image(r, *t);
            if (r.Done() && t->IsValid())
            {
                SetStatus(id, "Cooked");
                return t;
            }
        }
        if (mipmaps && source->GetNumMips() == 1)
        {
            auto mipped = std::make_shared<FTexture>(*source);
            mipped->GenerateMips();
            source = std::move(mipped);
        }
        auto bake = [source, file](bool& saved)
        {
            auto t = std::make_shared<FTexture>(source->EncodeBC7());
            std::vector<uint8_t> packed;
            Writer writer{packed};
            Image(writer, *t);
            saved = Store(file, packed);
            return t;
        };
        if (!background)
        {
            bool saved{};
            auto result = bake(saved);
            return saved ? result : nullptr;
        }
        {
            std::lock_guard lock(mutex);
            auto [it, inserted] = pending.try_emplace(key);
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
                                  bool saved{};
                                  bake(saved);
                                  String status = saved ? "Cooked" : "Cache write failed";
                                  std::vector<String> ids;
                                  {
                                      std::lock_guard lock(self->mutex);
                                      ids = std::move(self->pending.at(key));
                                      self->pending.erase(key);
                                  }
                                  self->completed.notify_all();
                                  for (auto const& id : ids)
                                      self->SetStatus(id, status);
                              });
        return source;
    }

    std::vector<uint8_t> ProjectLibrary::Geometry(Asset::Mesh const& mesh, MeshUsage usage)
    {
        auto key = Format("{}-{}{}.mesh", MeshKey(mesh), int(usage.rigid), int(usage.skinned));
        auto path = products / key.c_str();
        auto bytes = Product(path);
        if (bytes.empty())
        {
            Writer writer{bytes};
            if (!WriteCookedGeometry(writer, mesh, usage))
                return {};
            if (!Store(path, bytes))
                return {};
        }
        return bytes;
    }
    SharedPtr<FTexture> ProjectLibrary::EnvironmentSource(ProjectAsset const& asset, bool force)
    {
        auto source = fs::u8path(Source(asset).c_str());
        auto digest = FileDigest(source, force);
        if (digest.IsNil())
            return {};
        auto path = products / (std::string(ID(digest).c_str()) + ".hdrimage");
        auto bytes = Product(path);
        if (!bytes.empty())
        {
            Reader r{bytes};
            auto t = std::make_shared<FTexture>(GLOBAL_ALLOC);
            Image(r, *t);
            if (r.Done() && t->IsValid())
                return t;
        }
        bytes = Read(source);
        if (FUUID::FromBytes(bytes.data(), bytes.size()) != digest)
            return {};
        auto t = Asset::DecodeEnvironmentMap(bytes);
        if (!t)
            return {};
        bytes.clear();
        Writer w{bytes};
        Image(w, *t);
        if (!Store(path, bytes))
            return {};
        return t;
    }
    bool ProjectLibrary::Environment(FTexture const& image, FEnvironmentLighting& out, JobSystem* workers)
    {
        auto path = products / (std::string(ImageKey(image).c_str()) + ".lighting");
        auto transfer = [&](auto& codec)
        {
            codec(out.sh, out.averageRadiance);
            Image(codec, out.marginal);
            Image(codec, out.conditional);
            Image(codec, out.specular);
        };
        auto bytes = Product(path);
        if (!bytes.empty())
        {
            Reader r{bytes};
            transfer(r);
            if (r.Done() && out.marginal.IsValid() && out.conditional.IsValid() && out.specular.IsValid())
                return true;
        }
        PrepareEnvironmentMap(image, out, workers, GLOBAL_ALLOC);
        bytes.clear();
        Writer w{bytes};
        transfer(w);
        return Store(path, bytes);
    }
} // namespace Editor
