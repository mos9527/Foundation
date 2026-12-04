#include <SDL3/SDL.h>
#include <unordered_set>
#include "DocumentCodec.hpp"

namespace Editor
{
    namespace
    {
        using namespace DocumentIO;
        constexpr char magic[] = "Foundation document";
        constexpr uint32_t version = 4;

        template <class A, class M>
        void MeshFields(A& a, M& m)
        {
            a.array(m.vertices);
            a.array(m.indices);
            a.array(m.joints);
            a.array(m.weights);
        }
        template <class T>
        struct ResourceTable
        {
            std::unordered_map<T const*, uint32_t> indices;
            std::vector<T const*> values;
            uint32_t Index(SharedPtr<const T> const& p)
            {
                if (!p)
                    return UINT32_MAX;
                auto [it, added] = indices.emplace(p.get(), uint32_t(values.size()));
                if (added)
                    values.push_back(p.get());
                return it->second;
            }
        };
        bool TextureValid(FTexture const& t)
        {
            uint32_t w = t.GetWidth(), h = t.GetHeight(), d = t.GetDepth(), layers = t.GetNumLayers();
            if (t.magic != DDS_MAGIC || !w || !h || !d || !layers ||
                t.GetNumMips() > std::bit_width(std::max({w, h, d})))
                return false;
            const uint32_t block = t.GetBlockSize(), unit = block ? block : t.GetBpp() / 8;
            if (!unit || w > 65536 || h > 65536 || d > 65536)
                return false;
            uint64_t bytes = FTextureHeader::CalculateTextureImageSize(w, h, d, t.GetNumMips(), unit, block ? 4 : 1);
            return bytes && bytes <= UINT32_MAX / layers && bytes * layers == t.bytes.size();
        }
        template <class T>
        bool In(int64_t i, T const& collection)
        {
            return i >= 0 && uint64_t(i) < collection.size();
        }

        bool ReferencesValid(SceneData const& s)
        {
            std::vector<bool> live(s.nodes.size());
            for (int i : s.order)
            {
                if (!In(i, s.nodes) || live[i])
                    return false;
                int parent = s.nodes[i].parent;
                if (parent != -1 && (!In(parent, s.nodes) || !live[parent]))
                    return false;
                live[i] = true;
            }
            auto active = [&](int i) { return In(i, live) && live[i]; };
            for (auto const& skin : s.skins)
            {
                if (skin.joints.size() != skin.inverseBind.size())
                    return false;
                for (int j : skin.joints)
                    if (!In(j, s.nodes))
                        return false;
            }
            for (auto const& mesh : s.meshes)
            {
                if (!active(mesh.node))
                    return false;
                auto& m = *mesh.source;
                if (mesh.skin != -1)
                {
                    if (!In(mesh.skin, s.skins) || m.joints.size() != m.vertices.size() ||
                        m.weights.size() != m.vertices.size())
                        return false;
                    for (auto const& j : m.joints)
                        for (int k = 0; k < 4; ++k)
                            if (!In(j[k], s.skins[mesh.skin].joints))
                                return false;
                }
            }
            for (auto const& v : s.instances)
                if (!active(v.node) || !In(v.mesh, s.meshes) || !In(v.material, s.materials) ||
                    v.motionID == UINT64_MAX)
                    return false;
            for (auto m : s.materials)
            {
                bool valid = true;
                RemapTextures(m,
                              [&](uint32_t id)
                              {
                                  valid &= In(id, s.textures);
                                  return id;
                              });
                if (!valid)
                    return false;
            }
            for (auto const& t : s.textures)
                if (t.image->GetDimension() != RHITextureDimension::E2D)
                    return false;
            if (s.environmentMap &&
                (s.environmentMap->GetFormat() != RHIResourceFormat::R32G32B32A32SignedFloat ||
                 s.environmentMap->GetDimension() != RHITextureDimension::E2D))
                return false;
            for (auto const& c : s.cameras)
                if (!active(c.node) || c.projection < 0 || c.projection > 4)
                    return false;
            for (auto const& l : s.lights)
                if (!active(l.node) || (l.light.flags & kGSLightTypeMask) > kGSLightTypeRect ||
                    !std::isfinite(l.intensityScale) || l.intensityScale < 0)
                    return false;
            for (auto const& v : s.volumes)
                if (!active(v.node) || (!v.grids.empty() && !In(v.grid, v.grids)) ||
                    v.density->GetDimension() != RHITextureDimension::E3D)
                    return false;
            for (auto const& c : s.clips)
                for (auto const& ch : c.channels)
                    if (!active(ch.node) || ch.times.empty() || !std::is_sorted(ch.times.begin(), ch.times.end()) ||
                        unsigned(ch.path) > unsigned(ChannelPath::Scale) ||
                        unsigned(ch.interpolation) > unsigned(Interpolation::Cubic) ||
                        ch.values.size() != ch.times.size() * (ch.interpolation == Interpolation::Cubic ? 3 : 1))
                        return false;
            for (auto const& t : s.tracks)
                for (auto const& strip : t.strips)
                    if (!In(strip.clip, s.clips))
                        return false;
            if (s.components.empty())
                return true;
            std::unordered_map<uint64_t, std::unordered_set<StringView>> owners;
            for (const auto& c : s.components)
            {
                if (c.type.empty() || c.type == "Light" || c.type.find('\0') != String::npos ||
                    !owners[c.owner].insert(c.type).second)
                    return false;
                std::unordered_set<StringView> names;
                for (const auto& f : c.fields)
                    if (f.name.empty() || f.name.find('\0') != String::npos || f.text.find('\0') != String::npos ||
                        !names.insert(f.name).second || f.type > ScriptFieldType::Clip || !std::isfinite(f.number) ||
                        f.target >= UINT64_MAX - 1)
                        return false;
            }
            for (int node : s.order)
                owners.erase(s.nodes[node].documentID);
            return owners.empty();
        }
    } // namespace

    bool IsDocumentPath(char const* path)
    {
        auto ext = std::strrchr(path, '.');
        return ext && !SDL_strcasecmp(ext, ".fndoc");
    }
    bool SaveDocumentFile(char const* path, DocumentImage const& image, String& error)
    {
        // Publish in one rename so a write or close failure preserves the previous file.
        String temp = Format("{}.{}-{}.tmp", path, SDL_GetTicksNS(), SDL_rand_bits());
        auto* file = SDL_IOFromFile(temp.c_str(), "wb");
        if (!file)
        {
            error = SDL_GetError();
            return false;
        }
        bool ok = true;
        auto write = [&](void const* ptr, size_t size)
        {
            if (ok && size)
                ok = SDL_WriteIO(file, ptr, size) == size;
        };
        auto number = [&](auto value) { write(&value, sizeof(value)); };
        auto bytes = [&](auto const& v)
        {
            number(uint64_t(v.size()));
            write(v.data(), v.size());
        };
        write(magic, sizeof(magic));
        number(version);
        ResourceTable<Asset::Mesh> meshes;
        ResourceTable<FTexture> textures;
        for (auto const& group : image)
        {
            number(uint64_t(group.size()));
            for (auto const& row : group)
            {
                number(row->id);
                number(meshes.Index(row->mesh));
                number(textures.Index(row->image));
                bytes(row->values);
            }
        }
        number(uint64_t(meshes.values.size()));
        for (auto* mesh : meshes.values)
        {
            std::vector<uint8_t> payload;
            Writer a{payload};
            MeshFields(a, *mesh);
            a(bool(mesh->curve));
            if (mesh->curve)
            {
                a(mesh->curve->bounds);
                a.array(mesh->curve->leaves);
            }
            write(payload.data(), payload.size());
        }
        number(uint64_t(textures.values.size()));
        for (auto* t : textures.values)
        {
            number(t->magic);
            number(t->header);
            number(t->header10);
            bytes(t->bytes);
        }
        if (!ok)
            error = SDL_GetError();
        if (!SDL_CloseIO(file) && ok)
        {
            ok = false;
            error = SDL_GetError();
        }
        if (ok && !SDL_RenamePath(temp.c_str(), path))
        {
            ok = false;
            error = SDL_GetError();
        }
        if (!ok)
            SDL_RemovePath(temp.c_str());
        return ok;
    }

    bool LoadDocumentFile(char const* path, SceneData& scene, String& error)
    {
        size_t size{};
        UniquePtr<void, decltype(&SDL_free)> file(SDL_LoadFile(path, &size), &SDL_free);
        if (!file)
        {
            error = SDL_GetError();
            return false;
        }
        error = "Invalid or truncated Foundation document.";
        Reader r{{static_cast<const uint8_t*>(file.get()), size}};
        char signature[sizeof(magic)]{};
        uint32_t fileVersion{};
        r.raw(signature, sizeof(signature));
        r(fileVersion);
        if (!r.ok || std::memcmp(signature, magic, sizeof(magic)))
            return false;
        if (fileVersion < 1 || fileVersion > version)
        {
            error = Format("Unsupported Foundation document version {}.", fileVersion);
            return false;
        }
        DocumentImage image;
        struct ResourceRef
        {
            std::shared_ptr<DocumentRow> row;
            uint32_t mesh, texture;
        };
        std::vector<ResourceRef> refs;
        std::unordered_set<uint64_t> ids;
        auto uniqueID = [&](uint64_t id) { return id && id < UINT64_MAX - 1 && ids.insert(id).second; };
        size_t sections = fileVersion < 3 ? size_t(Section::Components) : image.size();
        for (size_t k = 0; k < sections; ++k)
        {
            uint64_t count{};
            r(count);
            if (!r.ok || count > r.bytes.size() / 24 || count > INT32_MAX)
                return false;
            for (uint64_t i = 0; i < count; ++i)
            {
                ResourceRef ref{std::make_shared<DocumentRow>()};
                r(ref.row->id, ref.mesh, ref.texture);
                r.array(ref.row->values);
                if (!r.ok || (k >= size_t(Section::Nodes) && !uniqueID(ref.row->id)))
                    return false;
                // V2 appends a length-prefixed role tag to each node record.
                if (fileVersion == 1 && k == size_t(Section::Nodes))
                    ref.row->values.resize(ref.row->values.size() + sizeof(uint64_t), 0);
                if (fileVersion < 4 && k == size_t(Section::Lights))
                    Writer{ref.row->values}.field(1.f);
                image[k].push_back(ref.row);
                refs.emplace_back(std::move(ref));
            }
        }
        std::vector<SharedPtr<Asset::Mesh>> meshes;
        r.list(meshes,
               [&](auto& mesh)
               {
                   mesh = std::make_shared<Asset::Mesh>();
                   MeshFields(r, *mesh);
                   bool curve{};
                   r(curve);
                   if (curve)
                   {
                       auto data = std::make_shared<Asset::Curve>();
                       r(data->bounds);
                       r.array(data->leaves);
                       r.ok &= !data->leaves.empty();
                       mesh->curve = std::move(data);
                   }
                   else if (mesh->indices.empty() || mesh->indices.size() % 3)
                       r.ok = false;
                   for (auto index : mesh->indices)
                       if (!In(index, mesh->vertices))
                           r.ok = false;
               });
        std::vector<SharedPtr<FTexture>> textures;
        r.list(textures,
               [&](auto& t)
               {
                   t = std::make_shared<FTexture>(GLOBAL_ALLOC);
                   r(t->magic, t->header, t->header10);
                   r.array(t->bytes);
                   r.ok &= TextureValid(*t);
               });
        if (!r.Done())
            return false;
        for (auto& ref : refs)
        {
            if (ref.mesh != UINT32_MAX)
            {
                if (!In(ref.mesh, meshes))
                    return false;
                ref.row->mesh = meshes[ref.mesh];
            }
            if (ref.texture != UINT32_MAX)
            {
                if (!In(ref.texture, textures))
                    return false;
                ref.row->image = textures[ref.texture];
            }
        }
        SceneData decoded;
        if (!DecodeDocument(image, decoded) || !ReferencesValid(decoded))
            return false;
        for (auto const& c : decoded.clips)
            for (auto const& ch : c.channels)
                if (!uniqueID(ch.documentID))
                    return false;
        for (auto const& t : decoded.tracks)
            for (auto const& s : t.strips)
                if (!uniqueID(s.documentID))
                    return false;
        scene = std::move(decoded);
        error.clear();
        return true;
    }
} // namespace Editor
