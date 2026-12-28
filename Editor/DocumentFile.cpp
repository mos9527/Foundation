#include "Wave.hpp"
#include <Core/Hash.hpp>
#include <SDL3/SDL.h>
#include "CookedGeometry.hpp"
#include "ProjectLibrary.hpp"
#include "ProductCache.hpp"

namespace Editor
{
    namespace
    {
        using namespace DocumentIO;
        constexpr char magic[] = "Foundation document";
        constexpr uint32_t sceneMagic = fourCC("FSCN"), desktopProfile = fourCC("PCVK"), sceneVersion = 45;

        template <class T>
        struct ResourceTable
        {
            HashMap<T const*, uint32_t> indices;
            Vector<T const*> values;
            ResourceTable() : indices(GLOBAL_ALLOC), values(GLOBAL_ALLOC) {}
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

        bool ReferencesValid(SceneData const& s, bool resolving = false)
        {
            Vector<bool> live(s.nodes.size(), false, GLOBAL_ALLOC);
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
                if ((skin.root != -1 && !In(skin.root, s.nodes)) ||
                    (skin.animatorRoot != -1 && !In(skin.animatorRoot, s.nodes)) ||
                    skin.joints.size() != skin.inverseBind.size())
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
                if (!resolving && !m.targets.empty() && s.nodes[mesh.node].shapeKeys.size() != m.targets.size())
                    return false;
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
                    v.motionID == UINT64_MAX ||
                    (!resolving && s.meshes[v.mesh].Deformable() && s.meshes[v.mesh].node != v.node))
                    return false;
            for (auto m : s.materials)
            {
                bool valid = m.cullMode <= GSCullMode::Front && m.alphaMode <= GSAlphaMode::Discard &&
                             m.alphaCutoff >= 0.f && m.alphaCutoff <= 1.f && m.unlit <= 1u;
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
            for (size_t i = 0; i < s.probeRegions.size(); ++i)
            {
                auto const& region = s.probeRegions[i];
                if (!active(region.node) || s.ProbeIndex(region.node) != int(i))
                    return false;
            }
            for (auto const& v : s.volumes)
                if (!active(v.node) || (!v.grids.empty() && !In(v.grid, v.grids)) ||
                    v.density->GetDimension() != RHITextureDimension::E3D)
                    return false;
            for (auto const& c : s.clips)
                for (auto const& ch : c.channels)
                    if (resolving && !c.assetID.empty() && c.targetRoot)
                        continue;
                    else if (!active(ch.node) || !ch.keys || ch.keys->times.empty() ||
                             !std::is_sorted(ch.keys->times.begin(), ch.keys->times.end()) ||
                             unsigned(ch.path) > unsigned(ChannelPath::Weights) ||
                             (ch.path == ChannelPath::Weights && s.nodes[ch.node].shapeKeys.empty()) ||
                             unsigned(ch.interpolation) > unsigned(Interpolation::Cubic) ||
                             ch.keys->values.size() !=
                                 ch.keys->times.size() * (ch.interpolation == Interpolation::Cubic ? 3 : 1) *
                                 (ch.path == ChannelPath::Weights ? (s.nodes[ch.node].shapeKeys.size() + 3) / 4 : 1))
                        return false;
            for (auto const& t : s.tracks)
            {
                auto& data = t.data;
                if (!std::isfinite(data.start) || !std::isfinite(data.end) || data.start < 0 || data.end < data.start ||
                    (!data.type.empty() && !t.strips.empty()) || data.type.find('\0') != String::npos)
                    return false;
                for (auto& m : data.markers)
                    if (m.name.empty() || !std::isfinite(m.time) || m.time < 0)
                        return false;
                HashSet<uint64_t> players(GLOBAL_ALLOC);
                for (auto& b : data.bindings)
                    if (!b.player || !players.insert(b.player).second || b.player >= UINT64_MAX - 1 ||
                        b.target >= UINT64_MAX - 1)
                        return false;
                HashSet<StringView> names(GLOBAL_ALLOC);
                for (auto& p : data.parameters)
                    if (p.name.empty() || !names.insert(p.name).second || !std::isfinite(p.value))
                        return false;
                if (t.sequence >= UINT64_MAX - 1)
                    return false;
                for (auto const& strip : t.strips)
                    if (!In(strip.clip, s.clips))
                        return false;
            }
            HashSet<StringView> modulePaths(GLOBAL_ALLOC);
            for (auto const& module : s.modules)
                if (module.Name().empty() || !modulePaths.insert(module.path).second)
                    return false;
            if (s.components.empty())
                return true;
            HashMap<uint64_t, HashSet<StringView>> owners(GLOBAL_ALLOC);
            for (const auto& c : s.components)
            {
                if (c.type.empty() || c.type == "Light" || c.type.find('\0') != String::npos ||
                    (!owners.try_emplace(c.owner, GLOBAL_ALLOC).first->second.insert(c.type).second &&
                     c.type != "LuaBehaviour"))
                    return false;
                if (c.type == "ReflectionProbe" && !c.reflection.Valid()) return false;
                if (c.type == "AudioPlayer" && !AudioSettings{}.Read(c))
                    return false;
                if (c.type == "Animator" && s.MixerError(0, c.mixer))
                    return false;
                if (c.type == "Armature")
                {
                    if (c.fields.size() != 1 || c.fields[0].name != "root" || c.fields[0].type != ScriptFieldType::Node)
                        return false;
                    HashSet<uint64_t> sources(GLOBAL_ALLOC), targets(GLOBAL_ALLOC);
                    for (auto& b : c.bones)
                        if (!b.source || !b.target || b.source >= UINT64_MAX - 1 || b.target >= UINT64_MAX - 1 ||
                            !sources.insert(b.source).second || !targets.insert(b.target).second)
                            return false;
                }
                if (c.type == "Timeline")
                {
                    auto const& p = c.timeline;
                    if (!p.sequence || p.sequence >= UINT64_MAX - 1 || !std::isfinite(p.speed) || p.speed <= 0 ||
                        !std::isfinite(p.offset) || p.offset < 0)
                        return false;
                    HashSet<uint64_t> sources(GLOBAL_ALLOC);
                    for (auto const& slot : p.slots)
                        if (!slot.source || slot.source >= UINT64_MAX - 1 || slot.target >= UINT64_MAX - 1 ||
                            !sources.insert(slot.source).second)
                            return false;
                }
                HashSet<StringView> names(GLOBAL_ALLOC);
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
    bool IsCookedScenePath(char const* path)
    {
        auto ext = std::strrchr(path, '.');
        return ext && !SDL_strcasecmp(ext, ".fscn");
    }

    static bool WriteSceneFile(char const* path, DocumentImage const& image, bool cooked, String& error,
                               ProjectLibrary* library, bool cacheTemplate = false)
    {
        HashMap<Asset::Mesh const*, MeshUsage> usage(GLOBAL_ALLOC);
        HashMap<FTexture const*, SharedPtr<const FTexture>> products(GLOBAL_ALLOC);
        DocumentImage runtime;
        Vector<ProbeRegion> regions(GLOBAL_ALLOC);
        SharedPtr<const FLightmap> cookedLightmap;
        bool cookedLightmapEnabled{};
        if (cooked)
        {
            SceneData scene;
            if (!DecodeDocument(image, scene) || !ReferencesValid(scene))
            {
                error = "Cannot cook invalid scene records.";
                return false;
            }
            for (auto const& component : scene.components)
            {
                if (component.type != "ReflectionProbe")
                    continue;
                auto owner = std::ranges::find(scene.nodes, component.owner, &Node::documentID);
                auto const& probe = component.reflection;
                if (!probe.capture || owner == scene.nodes.end() || !owner->visible)
                    continue;
                auto pivot = glm::translate(scene.RestWorld(int(owner - scene.nodes.begin())), owner->origin);
                if (!probe.MatchesOrigin(pivot))
                {
                    error = Format("Reflection probe '{}' moved. Rebake or clear it before cooking.", owner->name);
                    return false;
                }
            }
            for (auto& region : scene.probeRegions)
            {
                if (!region.field || !scene.ProbeVisible(region))
                    continue;
                region.name = scene.ProbeName(region);
                auto& v = *region.field;
                if (!scene.ProbeGridMatches(region) || !scene.MatchesProbeSource(v) ||
                    !v.Valid())
                {
                    error = Format("Probe volume '{}' is stale or invalid. Rebake or clear it before cooking.",
                                   region.name);
                    return false;
                }
                regions.push_back(region);
            }
            cookedLightmapEnabled = scene.lightmap.enabled;
            if (scene.lightmap.field)
            {
                if (!scene.lightmap.Valid() ||
                    !scene.MatchesLightmapSource(*scene.lightmap.field, scene.lightmap.sceneHash))
                {
                    error = "Lightmap is stale or invalid. Rebake or clear it before cooking.";
                    return false;
                }
                cookedLightmap = scene.lightmap.field;
            }
            for (auto& c : scene.components)
                if (c.type == "Armature" && !c.armatureIssue.empty())
                {
                    error = Format("Cannot cook Armature #{}: {}", c.documentID, c.armatureIssue);
                    return false;
                }
            for (auto& c : scene.components)
                if (c.type == "Animator")
                    if (auto issue = scene.MixerError(c.owner, c.mixer))
                    {
                        error = Format("Cannot cook Animator #{}: {}", c.documentID, issue);
                        return false;
                    }
            if (!scene.BakeTimelineSlots(error))
                return false;
            for (auto const& track : scene.tracks)
                if (!track.sequence)
                    for (auto const& strip : track.strips)
                        if (auto const& clip = scene.clips[strip.clip]; !clip.issue.empty())
                        {
                            error = Format("Cannot cook track '{}': {}", track.name, clip.issue);
                            return false;
                        }
            for (auto const& component : scene.components)
                for (auto const& field : component.fields)
                    if (field.type == ScriptFieldType::Clip && field.target)
                    {
                        auto it = std::ranges::find(scene.clips, field.target, &Clip::documentID);
                        if (it == scene.clips.end() || !it->issue.empty() ||
                            (component.type == "Animator" &&
                             scene.AnimatorClip(component.owner, int(it - scene.clips.begin())) < 0))
                        {
                            error = Format("Cannot cook {}.{} on node #{}: unresolved clip #{}.", component.type,
                                           field.name, component.owner, field.target);
                            return false;
                        }
                    }
            for (auto& node : scene.nodes)
                node.assetID.clear();
            // Keep the take UUID to resolve Animator references across cooked instances.
            for (auto& clip : scene.clips)
                clip.assetID.clear();
            for (auto& mesh : scene.meshes)
            {
                auto& streams = usage[mesh.source.get()];
                streams.revision = mesh.geometryRevision;
                if (!mesh.Deformable())
                    streams.rigid = true;
                else
                    streams.skinned = true;
            }
            if (cookedLightmap && cookedLightmap->meshLocal)
                for (auto const& inst : scene.instances)
                    if (inst.contributeGI && scene.nodes[inst.node].visible)
                        usage[scene.meshes[inst.mesh].source.get()].lightmap = true;
            for (auto& t : scene.textures)
            {
                if (library)
                {
                    String diagnostic;
                    auto product = library->MaterialTexture(t, nullptr, &diagnostic);
                    if (!product)
                    {
                        error = diagnostic.empty() ? Format("Failed to cache texture {}.", t.name) : std::move(diagnostic);
                        return false;
                    }
                    products[t.image.get()] = std::move(product);
                }
                t.assetID.clear();
                t.sourceRevision.clear();
            }
            for (auto& c : scene.components)
                if (c.type == "AudioPlayer")
                {
                    if (!EmbedAudio(c, library, error)) return false;
                }
                else if (c.type == "LuaBehaviour" && !c.scriptAsset.empty())
                {
                    if (!library)
                    {
                        error = Format("Missing library for script {}.", c.scriptName);
                        return false;
                    }
                    if (!library->ReadScript(c.scriptAsset, c.scriptName, c.scriptSource, error))
                        return false;
                    c.scriptAsset.clear();
                }
            if (library && !library->ReadModules(scene.modules, error))
                return false;
            uint64_t next = 1;
            for (auto& m : scene.meshes)
                m.assetID.clear();
            scene.environmentAsset.clear();
            CaptureDocument(scene, next, runtime,
                            Fields(Section::Textures) | Fields(Section::Meshes) | Fields(Section::Settings) |
                                Fields(Section::Components) | Fields(Section::Nodes) | Fields(Section::Clips));
        }
        // Publish in one rename so a write or close failure preserves the previous file.
        char uuid[40];
        String temp = Format("{}.{}.tmp", path, FUUID::Generate().Format(uuid, sizeof(uuid)));
        auto* file = SDL_IOFromFile(temp.c_str(), "wb");
        if (!file)
        {
            error = Format("Could not open temporary file for {} ({}).", path, SDL_GetError());
            return false;
        }
        bool ok = true;
        error.clear();
        auto write = [&](void const* ptr, size_t size)
        {
            if (ok && size && SDL_WriteIO(file, ptr, size) != size)
            {
                ok = false;
                error = Format("Could not write temporary file for {} ({}).", path, SDL_GetError());
            }
        };
        auto number = [&](auto value) { write(&value, sizeof(value)); };
        auto bytes = [&](auto const& v)
        {
            number(uint64_t(v.size()));
            write(v.data(), v.size());
        };
        if (cooked)
        {
            number(sceneMagic);
            number(sceneVersion);
            number(desktopProfile);
        }
        else
        {
            write(magic, sizeof(magic));
            number(templateVersion);
        }
        ResourceTable<Asset::Mesh> meshes;
        ResourceTable<FTexture> textures;
        for (size_t section = 0; section < image.size(); ++section)
        {
            bool runtimeResources = cooked &&
                (section == size_t(Section::Textures) || section == size_t(Section::Meshes) ||
                 section == size_t(Section::Settings) || section == size_t(Section::Components) ||
                 section == size_t(Section::Nodes) || section == size_t(Section::Clips));
            auto const& group = runtimeResources ? runtime[section] : image[section];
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
            Vector<uint8_t> payload(GLOBAL_ALLOC);
            Writer a{payload};
            if (cooked)
            {
                auto it = usage.find(mesh);
                if (library && it != usage.end())
                {
                    String diagnostic;
                    auto mapped = library->Geometry(*mesh, it->second, &diagnostic, mesh->importPart);
                    if (mapped.empty()) { error = std::move(diagnostic); ok = false; break; }
                    write(mapped.data(), mapped.size());
                    continue;
                }
                else if (it == usage.end() || !WriteCookedGeometry(a, *mesh, it->second))
                {
                    error = "Could not cook scene geometry.";
                    ok = false;
                    break;
                }
                write(payload.data(), payload.size());
                continue;
            }
            WriteMeshData(a, *mesh);
            write(payload.data(), payload.size());
        }
        number(uint64_t(textures.values.size()));
        for (auto* t : textures.values)
        {
            if (!ok)
                break;
            FTexture compressed(GLOBAL_ALLOC);
            if (cooked)
            {
                if (auto it = products.find(t); it != products.end())
                    t = it->second.get();
                if (!TextureValid(*t))
                {
                    error = "Could not cook invalid texture data.";
                    ok = false;
                    break;
                }
                if (t->GetViewDimension() == RHITextureDimension::E2D && t->GetDepth() == 1 &&
                    (t->GetFormat() == RHIResourceFormat::R8G8B8A8Srgb ||
                     t->GetFormat() == RHIResourceFormat::R8G8B8A8Unorm))
                {
                    compressed = t->EncodeBC7();
                    t = &compressed;
                }
            }
            number(t->magic);
            number(t->header);
            number(t->header10);
            bytes(t->bytes);
        }
        if (cooked)
        {
            number(uint32_t(regions.size()));
            Vector<unsigned char> payload(GLOBAL_ALLOC);
            for (auto& region : regions)
            {
                number(region.priority);
                number(region.blend);
                number(region.node);
                if (!EncodeProbeVolume(*region.field, payload))
                {
                    ok = false;
                    error = "Cannot encode cooked probe volume.";
                    break;
                }
                bytes(payload);
            }
            number(uint8_t(cookedLightmapEnabled));
            payload.clear();
            if (ok && cookedLightmap && !EncodeLightmap(*cookedLightmap, payload))
            {
                ok = false;
                error = "Cannot encode cooked lightmap.";
            }
            bytes(payload);
        }
        if (!SDL_CloseIO(file) && ok)
        {
            ok = false;
            error = Format("Could not close temporary file for {} ({}).", path, SDL_GetError());
        }
        if (ok && cacheTemplate)
        {
            error = InstallCacheFile(std::filesystem::u8path(temp.c_str()), std::filesystem::u8path(path), [&]
            {
                SceneData existing;
                String diagnostic;
                return LoadModelTemplate(path, existing, diagnostic);
            });
            ok = error.empty();
        }
        else if (auto ec = ok ? Platform::ReplaceFileGeneration(temp, path) : std::error_code{}; ec)
        {
            ok = false;
            error = Format("Could not replace {} ({}).", path, ec.message());
        }
        if (!ok || cacheTemplate)
            SDL_RemovePath(temp.c_str());
        return ok;
    }

    bool SaveJSONDocument(char const*, DocumentImage const&, String&, String const&);
    bool DecodeJSONDocument(Span<const uint8_t>, Vector<uint8_t>&, String&, Vector<ProbeReference>&,
                            LightmapReference&, RenderSettings&);
    bool SaveModelTemplate(char const* path, DocumentImage const& image, String& error, bool cacheProduct)
    {
        return WriteSceneFile(path, image, false, error, nullptr, cacheProduct);
    }

    bool SaveDocumentFile(char const* path, DocumentImage const& image, String& error, String const& assetFolder)
    {
        return SaveJSONDocument(path, image, error, assetFolder);
    }

    bool CookDesktopScene(char const* path, DocumentImage const& image, String& error, ProjectLibrary* library)
    {
        return WriteSceneFile(path, image, true, error, library);
    }

    enum class ProjectAccess { None, Existing, Editor, Rebake };

    static bool ReadSceneFile(char const* path, SceneData& scene, bool cooked, String& error,
                              SharedPtr<ProjectLibrary>& library, JobSystem* workers, std::atomic_bool const& cancel,
                              ProjectAccess access = ProjectAccess::Existing)
    {
        auto file = AssetBytes::Open(path);
        size_t size = file.size();
        if (!file)
        {
            error = Format("Cannot map scene {}", path);
            return false;
        }
        error = cooked ? "Invalid or truncated cooked Foundation scene." : "Invalid or truncated Foundation document.";
        Reader r{file.Bytes()};
        r.backing = file;
        Vector<uint8_t> decodedJSON(GLOBAL_ALLOC);
        Vector<ProbeReference> probeFiles(GLOBAL_ALLOC);
        LightmapReference lightmapRef;
        RenderSettings renderSettings;
        auto first = std::ranges::find_if(r.bytes, [](uint8_t c) { return !std::isspace(c); });
        bool bom = size >= 3 && r.bytes[0] == 0xef && r.bytes[1] == 0xbb && r.bytes[2] == 0xbf;
        if (!cooked && access != ProjectAccess::None)
        {
            if (!(bom || (first != r.bytes.end() && *first == '{')))
                return false;
            if (!DecodeJSONDocument(r.bytes, decodedJSON, error, probeFiles, lightmapRef, renderSettings))
                return false;
            r.backing = AssetBytes::FromOwned(std::move(decodedJSON));
            r.bytes = r.backing.Bytes();
        }
        uint32_t fileVersion = templateVersion;
        if (cooked)
        {
            uint32_t signature{}, format{}, profile{};
            r(signature, format);
            if (!r.ok || signature != sceneMagic)
                return false;
            if (format != sceneVersion)
            {
                error = Format("Unsupported FSCN version {} (expected {}).", format, sceneVersion);
                return false;
            }
            r(profile);
            if (profile != desktopProfile)
            {
                error = "Unsupported FSCN target profile.";
                return false;
            }
        }
        else
        {
            char signature[sizeof(magic)]{};
            r.raw(signature, sizeof(signature));
            if (!r.ok || std::memcmp(signature, magic, sizeof(magic)))
                return false;
            r(fileVersion);
            if (fileVersion != templateVersion && fileVersion != projectVersion)
            {
                error = Format("Unsupported Foundation document version {}.", fileVersion);
                return false;
            }
        }
        DocumentImage image;
        String assetFolder;
        if (fileVersion == projectVersion)
        {
            if (access == ProjectAccess::None) return false;
            r(assetFolder);
            if (!r.ok || assetFolder.empty()) return false;
            library = ProjectLibrary::Open(path, assetFolder, access == ProjectAccess::Editor, error);
            if (!library) return false;
        }
        struct ResourceRef
        {
            SharedPtr<DocumentRow> row;
            uint32_t mesh, texture;
        };
        Vector<ResourceRef> refs(GLOBAL_ALLOC);
        Vector<uint32_t> meshResources(GLOBAL_ALLOC);
        HashSet<uint64_t> ids(GLOBAL_ALLOC);
        auto uniqueID = [&](uint64_t id) { return id && id < UINT64_MAX - 1 && ids.insert(id).second; };
        for (size_t k = 0; k < image.size(); ++k)
        {
            uint64_t count{};
            r(count);
            if (!r.ok || count > r.bytes.size() / 24 || count > INT32_MAX)
                return false;
            for (uint64_t i = 0; i < count; ++i)
            {
                ResourceRef ref{ConstructShared<DocumentRow>(GLOBAL_ALLOC)};
                r(ref.row->id, ref.mesh, ref.texture);
                r.array(ref.row->values);
                if (!r.ok || (k >= size_t(Section::Nodes) && !uniqueID(ref.row->id)))
                    return false;
                image[k].push_back(ref.row);
                if (cooked && k == size_t(Section::Meshes))
                    meshResources.push_back(ref.mesh);
                refs.emplace_back(std::move(ref));
            }
        }
        Map<String, SceneData> models(GLOBAL_ALLOC);
        auto resolveModel = [&](String const& id) -> SceneData*
        {
            if (!r.ok) return nullptr;
            auto [model, added] = models.try_emplace(id);
            if (added)
            {
                auto asset = library->Find(id);
                if (!asset || asset->type != AssetType::Model)
                {
                    error = Format("Missing project model {}.", id);
                    r.ok = false;
                    return nullptr;
                }
                if (!library->Model(*asset, model->second, workers, cancel, error))
                {
                    r.ok = false;
                    return nullptr;
                }
            }
            return &model->second;
        };
        Vector<SharedPtr<const Asset::Mesh>> meshes(GLOBAL_ALLOC);
        Vector<SharedPtr<const CookedGeometry>> geometry(GLOBAL_ALLOC);
        r.list(meshes,
               [&](auto& resource)
               {
                   bool linked{};
                   if (fileVersion == projectVersion) r(linked);
                   if (linked)
                   {
                       String id, part;
                       r(id, part);
                       auto* model = resolveModel(id);
                       if (!model) return;
                       auto& parts = model->meshes;
                       auto found = std::ranges::find(parts, part, &Mesh::part);
                       if (found == parts.end())
                       { error = Format("Missing project mesh {} in {}.", part, id); r.ok = false; return; }
                       resource = found->source;
                       return;
                   }
                   auto mesh = ConstructShared<Asset::Mesh>(GLOBAL_ALLOC);
                   resource = mesh;
                   if (cooked)
                   {
                       r.ok = ReadCookedGeometry(r, *mesh, geometry.emplace_back());
                       return;
                   }
                   r.array(mesh->vertices);
                   r.array(mesh->indices);
                   r.array(mesh->joints);
                   r.array(mesh->weights);
                   MeshData kind{};
                   r(kind);
                   if (kind == MeshData::Curve)
                   {
                       auto data = ConstructShared<Asset::Curve>(GLOBAL_ALLOC);
                       r(data->bounds);
                       r.array(data->leaves);
                       r.ok &= !data->leaves.empty();
                       mesh->curve = std::move(data);
                   }
                   else
                   {
                       if (kind == MeshData::Morph)
                       {
                           r.array(mesh->lightmapUV);
                           r.ok &= mesh->lightmapUV.empty() || mesh->lightmapUV.size() == mesh->vertices.size();
                           MorphFields(r, *mesh);
                       }
                       else if (kind == MeshData::TrianglesUV1)
                       {
                           r.array(mesh->lightmapUV);
                           r.ok &= mesh->lightmapUV.size() == mesh->vertices.size();
                       }
                       else if (kind != MeshData::Triangles)
                           r.ok = false;
                       r.ok &= !mesh->indices.empty() && mesh->indices.size() % 3 == 0;
                   }
                   for (auto index : std::as_const(mesh->indices))
                       if (!In(index, mesh->vertices))
                           r.ok = false;
               });
        Vector<SharedPtr<const FTexture>> textures(GLOBAL_ALLOC);
        Map<FTexture const*, SceneTexture> linkedTextures(GLOBAL_ALLOC);
        r.list(textures,
               [&](auto& resource)
               {
                   uint8_t linked{};
                   if (fileVersion == projectVersion) r(linked);
                   if (linked)
                   {
                       SceneTexture src;
                       bool gamma{};
                       r(src.assetID, gamma);
                       if (linked == 2)
                       {
                           r(src.part);
                           auto* model = resolveModel(src.assetID);
                           if (!model) return;
                           auto found = std::ranges::find(model->textures, src.part, &SceneTexture::part);
                           if (found == model->textures.end())
                           { error = Format("Missing project image {} in {}.", src.part, src.assetID); r.ok = false; return; }
                           resource = found->image;
                           linkedTextures.emplace(resource.get(), *found);
                           return;
                       }
                       if (linked != 1) { r.ok = false; return; }
                       auto asset = library->Find(src.assetID);
                       if (r.ok && asset && asset->type == AssetType::Environment)
                       {
                           resource = library->EnvironmentSource(*asset, false);
                           if (!resource) { error = Format("Could not decode {}.", asset->path); r.ok = false; }
                           return;
                       }
                       if (!r.ok || src.assetID.empty() || !library->RefreshTexture(src, gamma, error)) { r.ok = false; return; }
                       resource = src.image;
                       linkedTextures.emplace(resource.get(), std::move(src));
                       return;
                   }
                   auto t = ConstructShared<FTexture>(GLOBAL_ALLOC, GLOBAL_ALLOC);
                   resource = t;
                   r(t->magic, t->header, t->header10);
                   r.array(t->bytes);
                   r.ok &= TextureValid(*t);
               });
        if (cooked)
        {
            uint32_t count{};
            r(count);
            if (!r.ok || count > 64)
                return false;
            for (uint32_t i = 0; i < count; ++i)
            {
                ProbeReference ref;
                auto& a = ref.region;
                r(a.priority, a.blend, a.node);
                uint64_t size{};
                r(size);
                if (!r.ok || !size || size > r.bytes.size() || !std::isfinite(a.blend) || a.blend < 0)
                    return false;
                auto field = ConstructShared<FProbeVolume>(GLOBAL_ALLOC);
                auto payload = r.take(size_t(size));
                if (!DecodeProbeVolume(payload.Bytes(), *field, payload))
                {
                    error = "Invalid cooked diffuse probe field.";
                    return false;
                }
                a.Adopt(*field);
                a.field = std::move(field);
                probeFiles.push_back(std::move(ref));
            }
            uint8_t lmEnabled{};
            uint64_t lmSize{};
            r(lmEnabled, lmSize);
            if (!r.ok || lmEnabled > 1 || lmSize > r.bytes.size())
                return false;
            lightmapRef.present = lmEnabled || lmSize > 0;
            lightmapRef.lightmap.enabled = lmEnabled != 0;
            if (lmSize)
            {
                auto field = ConstructShared<FLightmap>(GLOBAL_ALLOC);
                auto payload = r.take(size_t(lmSize));
                if (!DecodeLightmap(payload.Bytes(), *field))
                {
                    error = "Invalid cooked lightmap.";
                    return false;
                }
                lightmapRef.lightmap.Adopt(*field);
                lightmapRef.lightmap.field = std::move(field);
            }
        }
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
        if (!DecodeDocument(image, decoded) || !ReferencesValid(decoded, bool(library)))
            return false;
        for (auto const& c : decoded.clips)
            for (auto const& ch : c.channels)
                if (!uniqueID(ch.documentID))
                    return false;
        for (auto const& t : decoded.tracks)
            for (auto const& s : t.strips)
                if (!uniqueID(s.documentID))
                    return false;
        if (library)
        {
            // Animation-only sources need resolution even when no mesh refers to them.
            for (auto& clip : decoded.clips)
            {
                if (clip.assetID.empty() || !clip.targetRoot || models.contains(clip.assetID))
                    continue;
                auto asset = library->Find(clip.assetID);
                if (!asset || asset->type != AssetType::Model)
                {
                    clip.channels.clear();
                    clip.issue = Format("Missing source for '{}'. Relink it in Assets.", clip.name);
                }
                else if (!resolveModel(clip.assetID))
                    return false;
            }
            for (auto const& [id, model] : models)
                ProjectLibrary::UpdateModel(decoded, model, id);
            if (!ReferencesValid(decoded))
                return false;
            uint64_t next = 1;
            for (auto id : ids)
                next = std::max(next, id + 1);
            for (auto& track : decoded.tracks)
            {
                next = std::max(next, track.sequence + 1);
                for (auto& binding : track.data.bindings)
                    next = std::max({next, binding.player + 1, binding.target + 1});
            }
            for (auto& c : decoded.components)
                next = std::max(next, c.timeline.sequence + 1);
            for (auto const& component : decoded.components)
                for (auto const& field : component.fields)
                    next = std::max(next, field.target + 1);
            for (auto& clip : decoded.clips)
                for (auto& ch : clip.channels)
                    if (!ch.documentID)
                    {
                        if (next >= UINT64_MAX - 1)
                            return false;
                        ch.documentID = next++;
                    }
        }
        for (auto& t : decoded.textures)
            if (auto it = linkedTextures.find(t.image.get()); it != linkedTextures.end())
            {
                t.assetID = it->second.assetID;
                t.sourceRevision = it->second.sourceRevision;
                t.opaqueAlpha = it->second.opaqueAlpha;
            }
        if (cooked)
            for (size_t i = 0; i < decoded.meshes.size(); ++i)
            {
                auto& m = decoded.meshes[i];
                if (!m.Deformable())
                {
                    m.cooked = geometry[meshResources[i]];
                    if (!m.cooked)
                        return false;
                    m.lightmapCooked = m.cooked->mesh.uv1.count == m.cooked->mesh.vertexCount;
                }
            }
        if (access != ProjectAccess::None)
        {
            decoded.MigrateTimeline();
            decoded.MigrateArmatures();
        }
        for (auto& ref : probeFiles)
        {
            auto& region = ref.region;
            if (!cooked)
            {
                auto it = std::ranges::find(decoded.nodes, ref.owner, &Node::documentID);
                if (!ref.owner || it == decoded.nodes.end())
                {
                    error = "Probe volume refers to a missing node.";
                    return false;
                }
                region.node = int(it - decoded.nodes.begin());
            }
            if (region.node < 0 || std::ranges::find(decoded.order, region.node) == decoded.order.end() ||
                decoded.ProbeIndex(region.node) >= 0)
            {
                error = "Invalid or duplicate probe volume owner.";
                return false;
            }
            region.name = decoded.nodes[region.node].name;
            if (cooked && !decoded.SetProbeWorldGrid(region, region.grid))
                return false;
            if (!ref.file.empty())
            {
                auto filename = ProjectLibrary::Text(std::filesystem::u8path(path).parent_path() / ref.file.c_str());
                auto probes = ConstructShared<FProbeVolume>(GLOBAL_ALLOC);
                String issue;
                if (!LoadProbeVolume(filename.c_str(), *probes))
                    issue = Format("Could not load probe field {}. Rebake to replace it.", ref.file);
                else if (!decoded.MatchesProbeSource(*probes))
                    issue = Format("Probe volume '{}' is stale. Rebake after scene changes.", region.name);
                if (!issue.empty())
                {
                    if (access != ProjectAccess::Editor && access != ProjectAccess::Rebake)
                    {
                        error = issue;
                        return false;
                    }
                    decoded.probeIssue = issue;
                }
                else
                    region.field = std::move(probes);
            }
            decoded.probeRegions.push_back(std::move(region));
        }
        if (lightmapRef.present)
        {
            decoded.lightmap = std::move(lightmapRef.lightmap);
            if (cooked)
            {
                if (decoded.lightmap.field)
                {
                    if (!decoded.MatchesLightmapSource(*decoded.lightmap.field))
                    {
                        error = "Invalid cooked lightmap bindings.";
                        return false;
                    }
                    for (auto const& inst : decoded.instances)
                        if (inst.contributeGI && decoded.nodes[inst.node].visible)
                        {
                            auto const& m = decoded.meshes[inst.mesh];
                            if (!m.cooked || m.cooked->mesh.uv1.count != m.cooked->mesh.vertexCount)
                            {
                                error = "Cooked lightmap receiver is missing UV1.";
                                return false;
                            }
                        }
                }
            }
            else if (!lightmapRef.file.empty())
            {
                auto filename = ProjectLibrary::Text(std::filesystem::u8path(path).parent_path() / lightmapRef.file.c_str());
                auto map = ConstructShared<FLightmap>(GLOBAL_ALLOC);
                String issue;
                if (!LoadLightmap(filename.c_str(), *map))
                    issue = Format("Could not load lightmap {}. Rebake to replace it.", lightmapRef.file);
                else if (!decoded.MatchesLightmapSource(*map, decoded.lightmap.sceneHash))
                    issue = "Lightmap is stale. Rebake after scene changes.";
                if (!issue.empty())
                {
                    if (access != ProjectAccess::Editor && access != ProjectAccess::Rebake)
                    {
                        error = issue;
                        return false;
                    }
                    decoded.lightmapIssue = issue;
                    decoded.lightmap.sceneHash = 0;
                }
                else
                {
                    decoded.lightmap.Adopt(*map);
                    decoded.lightmap.field = std::move(map);
                }
            }
        }
        decoded.assetFolder = std::move(assetFolder);
        decoded.renderSettings = std::move(renderSettings);
        scene = std::move(decoded);
        error.clear();
        return true;
    }

    bool LoadDocumentFile(char const* path, SceneData& scene, String& error)
    {
        SharedPtr<ProjectLibrary> project;
        return LoadProjectDocument(path, scene, error, project, nullptr, std::atomic_bool{});
    }
    bool LoadModelTemplate(char const* path, SceneData& scene, String& error)
    {
        SharedPtr<ProjectLibrary> unused;
        return ReadSceneFile(path, scene, false, error, unused, nullptr, std::atomic_bool{}, ProjectAccess::None);
    }
    bool LoadEditorProject(char const* path, SceneData& scene, String& error, SharedPtr<ProjectLibrary>& library,
                           JobSystem* workers, std::atomic_bool const& cancel)
    {
        SharedPtr<ProjectLibrary> opened;
        if (!ReadSceneFile(path, scene, false, error, opened, workers, cancel, ProjectAccess::Editor))
        {
            if (error.empty()) error = "Invalid or truncated Foundation document.";
            return false;
        }
        if (!opened)
        {
            // Keep portable documents untouched on disk until the next explicit save.
            opened = ProjectLibrary::Open(path, "Assets", true, error);
            if (!opened || !opened->ImportEmbeddedAssets(scene, error))
                return false;
            scene.assetFolder = "Assets";
        }
        if (scene.name.empty())
            scene.name = ProjectLibrary::Text(std::filesystem::u8path(path).stem());
        library = std::move(opened);
        return true;
    }

    bool LoadProjectDocument(char const* path, SceneData& scene, String& error, SharedPtr<ProjectLibrary>& library,
                             JobSystem* workers, std::atomic_bool const& cancel, bool allowStaleLighting)
    {
        bool ok = ReadSceneFile(path, scene, false, error, library, workers, cancel,
                                allowStaleLighting ? ProjectAccess::Rebake : ProjectAccess::Existing);
        if (!ok && error.empty()) error = "Invalid or truncated Foundation document.";
        return ok;
    }

    bool LoadCookedScene(char const* path, SceneData& scene, String& error)
    {
        SharedPtr<ProjectLibrary> unused;
        return ReadSceneFile(path, scene, true, error, unused, nullptr, std::atomic_bool{});
    }
} // namespace Editor
