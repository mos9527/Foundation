#include <Asset/Importer/GltfFiles.hpp>
#include <nlohmann/json.hpp>
#include "ProjectLibrary.hpp"

namespace Editor
{
    namespace
    {
        using Json = nlohmann::json;
        using JsonString = Json::string_t;

        String SourceKey(cgltf_data const& source, cgltf_extras const& extras, char const* name)
        {
            // cgltf parses mesh extras separately for morph names and only retains their JSON offsets.
            if (extras.start_offset < extras.end_offset && extras.end_offset <= source.json_size)
            {
                auto fields =
                    Json::parse(source.json + extras.start_offset, source.json + extras.end_offset, nullptr, false);
                for (auto field : {"foundation_id", "uuid"})
                    if (fields.contains(field) && fields[field].is_string() &&
                        !fields[field].get_ref<const JsonString&>().empty())
                        return Format("id:{}", fields[field].get_ref<const JsonString&>());
            }
            return Format("name:{}", name ? name : "");
        }

        // Anonymous resources can often be identified by the named objects that use them.
        // Sort the references so exporter ordering does not become part of the identity.
        String UsageKey(Vector<String>& uses)
        {
            if (uses.empty())
                return "name:";
            std::ranges::sort(uses);
            String key = "uses:";
            for (auto const& use : uses)
                key += Format("{}:{}", use.size(), use);
            return key;
        }

        // A duplicate key has no safe correspondence across revisions. Never pick the first match.
        void AssignIDs(ModelCatalog& result, ModelCatalog const* old)
        {
            using Key = Pair<PartType, String>;
            Map<Key, String> prior(GLOBAL_ALLOC);
            if (old)
                for (auto const& p : old->parts)
                {
                    auto [it, added] = prior.emplace(Key{p.type, p.key}, p.id);
                    if (!added)
                        it->second.clear();
                }
            Map<Key, size_t> counts(GLOBAL_ALLOC), labels(GLOBAL_ALLOC);
            for (auto const& p : result.parts)
            {
                ++counts[{p.type, p.key}];
                ++labels[{p.type, p.name}];
            }
            for (auto& p : result.parts)
            {
                Key key{p.type, p.key};
                if (counts[key] == 1)
                {
                    if (auto it = prior.find(key); it != prior.end())
                        p.id = it->second;
                }
                else
                    p.detail += " (ambiguous source identifier)";
                if (labels[{p.type, p.name}] > 1)
                    p.name += Format(" [{}]", p.index + 1);
                if (p.id.empty())
                {
                    char id[40];
                    p.id = FUUID::Generate().Format(id, sizeof(id));
                }
            }
        }
    } // namespace

    ModelPart const* ModelCatalog::Find(String const& id) const
    {
        auto part = std::ranges::find(parts, id, &ModelPart::id);
        return part == parts.end() ? nullptr : &*part;
    }

    ModelPart const* ModelCatalog::At(PartType type, size_t index) const
    {
        auto part = std::ranges::find_if(parts, [&](auto const& p) { return p.type == type && p.index == index; });
        return part == parts.end() ? nullptr : &*part;
    }

    String ModelCatalog::Encode() const
    {
        Json rows = Json::array();
        for (auto const& p : parts)
            rows.push_back({{"type", partNames[size_t(p.type)]},
                            {"id", p.id.c_str()},
                            {"name", p.name.c_str()},
                            {"key", p.key.c_str()},
                            {"index", p.index},
                            {"detail", p.detail.c_str()},
                            {"members", p.members},
                            {"uri", p.uri.c_str()}});
        Json keys = Json::array();
        for (auto const& k : nodeKeys)
            keys.push_back(k.c_str());
        Json doc{{"nodeKeys", std::move(keys)}, {"weightChannels", true},
                 {"revision", revision.c_str()},
                 {"defaultScene", defaultScene},
                 {"parts", std::move(rows)}};
        return doc.dump(-1, ' ', false, Json::error_handler_t::replace).c_str();
    }

    SharedPtr<const ModelCatalog> ModelCatalog::Decode(StringView text)
    {
        try
        {
            auto assign = [](String& dst, Json const& j)
            {
                auto const& s = j.get_ref<JsonString const&>();
                dst.assign(s.data(), s.size());
            };
            auto doc = Json::parse(text.begin(), text.end());
            auto result = ConstructShared<ModelCatalog>(GLOBAL_ALLOC);
            assign(result->revision, doc.at("revision"));
            result->defaultScene = doc.at("defaultScene").get<size_t>();
            result->hasNodeKeys = doc.contains("nodeKeys");
            result->hasWeightChannels = doc.value("weightChannels", false);
            if (result->hasNodeKeys)
            {
                auto const& keys = doc.at("nodeKeys");
                if (!keys.is_array())
                    return {};
                result->nodeKeys.reserve(keys.size());
                for (auto const& k : keys)
                    assign(result->nodeKeys.emplace_back(), k);
            }
            Set<String> ids(GLOBAL_ALLOC);
            for (auto const& row : doc.at("parts"))
            {
                auto const& typeStr = row.at("type").get_ref<JsonString const&>();
                auto type = std::ranges::find(partNames, StringView(typeStr.data(), typeStr.size()));
                if (type == std::end(partNames))
                    return {};
                auto& part = result->parts.emplace_back();
                part.type = PartType(type - partNames);
                assign(part.id, row.at("id"));
                if (part.id.size() != 36 || !ids.insert(part.id).second)
                    return {};
                assign(part.key, row.at("key"));
                assign(part.name, row.at("name"));
                assign(part.detail, row.at("detail"));
                assign(part.uri, row.at("uri"));
                part.index = row.at("index").get<size_t>();
                auto const& members = row.at("members");
                if (!members.is_array())
                    return {};
                part.members.reserve(members.size());
                for (auto const& m : members)
                    part.members.push_back(m.get<size_t>());
            }
            return result;
        }
        catch (std::exception const&)
        {
            return {};
        }
    }

    SharedPtr<const ModelCatalog> ModelCatalog::Read(char const* path, String const& revision,
                                                     ModelCatalog const* previous, String& error)
    {
        cgltf_options options{};
        Asset::GltfFiles files(options);
        cgltf_data* raw{};
        if (cgltf_parse_file(&options, path, &raw) != cgltf_result_success)
        {
            error = Format("Cannot index glTF source {}.", path);
            return {};
        }
        UniquePtr<cgltf_data, decltype(&cgltf_free)> file(raw, cgltf_free);
        auto const& d = *file;
        auto result = ConstructShared<ModelCatalog>(GLOBAL_ALLOC);
        result->revision = revision;
        result->defaultScene = d.scene ? size_t(d.scene - d.scenes) : 0;
        result->hasNodeKeys = true;
        result->hasWeightChannels = true;
        for (size_t i = 0; i < d.nodes_count; ++i)
        {
            auto key = SourceKey(d, d.nodes[i].extras, nullptr);
            // A bare glTF index is only meaningful within this exact source revision.
            if (key == "name:")
                key = Format("{}/{}", revision, i);
            result->nodeKeys.push_back(std::move(key));
        }
        auto& parts = result->parts;
        auto add = [&](PartType type, size_t index, char const* name, cgltf_extras const& extras,
                       String detail) -> ModelPart&
        {
            auto& p = parts.emplace_back();
            p.type = type;
            p.index = index;
            p.name = name && *name ? String(name) : Format("{} {}", partNames[size_t(type)], index + 1);
            p.key = SourceKey(d, extras, name);
            p.detail = std::move(detail);
            return p;
        };
        for (size_t i = 0; i < d.scenes_count; ++i)
        {
            auto& scene = d.scenes[i];
            auto& p = add(PartType::Scene, i, scene.name, scene.extras, Format("{} roots", scene.nodes_count));
            for (size_t j = 0; j < scene.nodes_count; ++j)
                p.members.push_back(scene.nodes[j] - d.nodes);
        }
        if (!d.scenes_count)
        {
            auto& scene = add(PartType::Scene, 0, "Default scene", {}, "All roots");
            for (size_t i = 0; i < d.nodes_count; ++i)
                if (!d.nodes[i].parent)
                    scene.members.push_back(i);
        }
        Vector<Vector<String>> meshUses(d.meshes_count, Vector<String>(GLOBAL_ALLOC), GLOBAL_ALLOC),
            materialUses(d.materials_count, Vector<String>(GLOBAL_ALLOC), GLOBAL_ALLOC),
            textureUses(d.textures_count, Vector<String>(GLOBAL_ALLOC), GLOBAL_ALLOC),
            imageUses(d.images_count, Vector<String>(GLOBAL_ALLOC), GLOBAL_ALLOC);
        for (size_t i = 0; i < d.nodes_count; ++i)
        {
            auto& n = d.nodes[i];
            if (n.mesh && !n.mesh->name)
                meshUses[n.mesh - d.meshes].push_back(SourceKey(d, n.extras, n.name));
        }
        for (size_t i = 0; i < d.meshes_count; ++i)
        {
            auto& mesh = d.meshes[i];
            size_t parent = parts.size();
            add(PartType::Mesh, i, mesh.name, mesh.extras, Format("{} primitives", mesh.primitives_count));
            if (parts[parent].key == "name:")
                parts[parent].key = UsageKey(meshUses[i]);
            for (size_t j = 0; j < mesh.primitives_count; ++j)
            {
                auto& prim = mesh.primitives[j];
                auto* material = prim.material;
                parts[parent].members.push_back(parts.size());
                auto& slot = add(PartType::Primitive, j, nullptr, prim.extras, {});
                if (material)
                {
                    slot.members.push_back(material - d.materials);
                    materialUses[material - d.materials].push_back(parts[parent].key);
                }
                if (mesh.primitives_count > 1 && slot.key == "name:" && material)
                    slot.key = SourceKey(d, material->extras, material->name);
                slot.key = Format("{}:{}/{}", parts[parent].key.size(), parts[parent].key, slot.key);
            }
        }
        for (size_t i = 0; i < d.materials_count; ++i)
        {
            auto& m = d.materials[i];
            auto& p = add(PartType::Material, i, m.name, m.extras, {});
            if (p.key == "name:")
                p.key = UsageKey(materialUses[i]);
            int semantic = 0;
            for (auto view : {&m.pbr_metallic_roughness.base_color_texture,
                              &m.pbr_metallic_roughness.metallic_roughness_texture,
                              &m.pbr_specular_glossiness.diffuse_texture,
                              &m.normal_texture,
                              &m.emissive_texture,
                              &m.transmission.transmission_texture,
                              &m.specular.specular_texture,
                              &m.specular.specular_color_texture,
                              &m.sheen.sheen_color_texture,
                              &m.sheen.sheen_roughness_texture,
                              &m.anisotropy.anisotropy_texture,
                              &m.clearcoat.clearcoat_texture,
                              &m.clearcoat.clearcoat_roughness_texture,
                              &m.occlusion_texture,
                              &m.clearcoat.clearcoat_normal_texture,
                              &m.volume.thickness_texture,
                              &m.pbr_specular_glossiness.specular_glossiness_texture,
                              &m.iridescence.iridescence_texture,
                              &m.iridescence.iridescence_thickness_texture,
                              &m.diffuse_transmission.diffuse_transmission_texture,
                              &m.diffuse_transmission.diffuse_transmission_color_texture})
            {
                if (view->texture)
                {
                    p.members.push_back(view->texture - d.textures);
                    textureUses[p.members.back()].push_back(Format("{}:{}", semantic, p.key));
                }
                ++semantic;
            }
            p.detail = Format("{} texture bindings", p.members.size());
        }
        const size_t imageBase = parts.size();
        for (size_t i = 0; i < d.images_count; ++i)
        {
            auto& image = d.images[i];
            auto& p = add(PartType::Image, i, image.name, image.extras, {});
            if (image.uri && std::strncmp(image.uri, "data:", 5))
            {
                p.uri = image.uri;
                p.uri.resize(cgltf_decode_uri(p.uri.data()));
                if (p.key == "name:")
                    p.key = "uri:" + p.uri;
            }
        }
        for (size_t i = 0; i < d.textures_count; ++i)
        {
            auto& t = d.textures[i];
            auto& p = add(PartType::Texture, i, t.name, t.extras, "Embedded image");
            if (t.image)
            {
                size_t index = t.image - d.images;
                p.members.push_back(index);
                auto& image = parts[imageBase + index];
                p.uri = image.uri;
                if (!p.uri.empty())
                    p.detail = p.uri;
                if (p.key == "name:")
                {
                    p.key = image.key == "name:" ? UsageKey(textureUses[i]) : image.key;
                    p.name = p.uri.empty() ? image.name : p.uri;
                }
                if (image.key == "name:")
                    imageUses[index].push_back(p.key);
            }
            if (t.sampler)
                p.detail += Format(" · wrap {}/{} · filters {}/{}", int(t.sampler->wrap_s), int(t.sampler->wrap_t),
                                   int(t.sampler->min_filter), int(t.sampler->mag_filter));
        }
        for (size_t i = 0; i < d.images_count; ++i)
            if (parts[imageBase + i].key == "name:")
                parts[imageBase + i].key = UsageKey(imageUses[i]);
        for (size_t i = 0; i < d.skins_count; ++i)
        {
            auto& s = d.skins[i];
            auto& p = add(PartType::Skin, i, s.name, s.extras, Format("{} joints", s.joints_count));
            for (size_t j = 0; j < s.joints_count; ++j)
                p.members.push_back(s.joints[j] - d.nodes);
        }
        for (size_t i = 0; i < d.animations_count; ++i)
        {
            auto& a = d.animations[i];
            auto& p = add(PartType::Clip, i, a.name, a.extras, {});
            float start = FLT_MAX, end = -FLT_MAX;
            bool timed = true;
            Set<size_t> targets(GLOBAL_ALLOC);
            for (size_t j = 0; j < a.channels_count; ++j)
                if (a.channels[j].target_node)
                {
                    p.members.push_back(a.channels[j].target_node - d.nodes);
                    targets.insert(p.members.back());
                    auto* sampler = a.channels[j].sampler;
                    auto* input = sampler ? sampler->input : nullptr;
                    if (input && input->has_min && input->has_max)
                    {
                        start = std::min(start, input->min[0]);
                        end = std::max(end, input->max[0]);
                    }
                    else
                        timed = false;
                }
            if (targets.empty())
            {
                parts.pop_back();
                continue;
            }
            p.detail = Format("{} animation channels", p.members.size());
            if (timed && end >= start)
                p.detail += Format(" · {:.3f} s ({:.3f} to {:.3f})", end - start, start, end);
            for (size_t index : targets)
            {
                String path;
                size_t depth = 0;
                for (auto* node = &d.nodes[index]; node && depth++ < d.nodes_count; node = node->parent)
                {
                    auto label = node->name && *node->name ? String(node->name) : Format("Node {}", node - d.nodes + 1);
                    path = path.empty() ? label : Format("{} / {}", label, path);
                }
                p.detail += Format("\n{}", path);
            }
        }
        AssignIDs(*result, previous);
        // Upgrading a sidecar without changing its source also preserves duplicate takes.
        if (previous && previous->revision == revision)
            for (auto& part : parts)
                if (auto* original = previous->At(part.type, part.index); original && original->key == part.key)
                    part.id = original->id;
        return result;
    }
} // namespace Editor
