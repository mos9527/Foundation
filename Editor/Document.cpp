#include "DocumentCodec.hpp"

namespace Editor
{
    namespace
    {
        using namespace DocumentIO;
        template <class A, class... T>
        void OptionalSource(A& a, String& id, T&... rest)
        {
            if constexpr (std::is_same_v<A, Reader>)
            {
                if (!a.bytes.empty())
                    a.group("asset source", [&] { a(id, rest...); });
            }
            else if (!id.empty())
                a.group("asset source", [&] { a(id, rest...); });
        }
        template <class A>
        void Transfer(A& a, Section section, SceneData& s, size_t i, bool frozen = false)
        {
#define DOC_VALUES(...) a.named(#__VA_ARGS__, __VA_ARGS__)
            switch (section)
            {
            case Section::Settings:
                DOC_VALUES(s.name, s.environment, s.environmentTint, s.environmentPower, s.environmentAzimuth,
                           s.exposure, s.sdrView, s.sdrViewLUT, s.useEnvironmentMap, s.emissiveNEE);
                OptionalSource(a, s.environmentAsset);
                break;
            case Section::Order:
                a.group("order", [&] { a.array(s.order); });
                break;
            case Section::Nodes:
                {
                    auto& n = s.nodes[i];
                    DOC_VALUES(n.name, n.parent, n.rest.position, n.rest.rotation, n.rest.scale, n.origin,
                               n.animationTranslationOffset, n.animationRotationOffset, n.animationScaleFactor, n.joint,
                               n.visible, frozen);
                    // A surviving skin can reference the last world matrix of a deleted joint.
                    a.group("world", [&] { if (frozen) a(n.world); });
                    DOC_VALUES(n.tag);
                    break;
                }
            case Section::Components:
                {
                    auto& c = s.components[i];
                    DOC_VALUES(c.owner, c.type);
                    a.group("fields",
                            [&]
                            {
                                a.list(c.fields,
                                       [&](ScriptField& f)
                                       {
                                           a(f.name, f.type);
                                           switch (f.type)
                                           {
                                           case ScriptFieldType::Boolean:
                                               a(f.boolean);
                                               break;
                                           case ScriptFieldType::Number:
                                               a(f.number);
                                               break;
                                           case ScriptFieldType::String:
                                               a(f.text);
                                               break;
                                           default:
                                               a(f.target);
                                               break;
                                           }
                                       });
                            });
                    break;
                }
            case Section::Skins:
                a.group("joints", [&] { a.array(s.skins[i].joints); });
                a.group("inverseBind", [&] { a.array(s.skins[i].inverseBind); });
                break;
            case Section::Materials:
                {
                    auto& m = s.materials[i];
                    a.group("name", [&] { a(s.materialNames[i]); });
                    DOC_VALUES(m.baseColorTexture, m.emissiveTexture, m.metallicRoughnessTexture, m.normalTexture,
                               m.normalScale, m.transmissionTexture, m.specularTexture, m.specularColorTexture,
                               m.anisotropyTexture, m.sheenColorTexture, m.sheenRoughnessTexture, m.clearcoatTexture,
                               m.clearcoatRoughnessTexture, m.baseColorFactor, m.emissiveFactor, m.metallicFactor,
                               m.roughnessFactor, m.transmissionFactor, m.ior, m.specularFactor, m.specularColorFactor,
                               m.anisotropyStrength, m.anisotropyRotation, m.sheenColorFactor, m.sheenRoughnessFactor,
                               m.clearcoatFactor, m.clearcoatRoughnessFactor, m.subsurfaceFactor, m.subsurfaceScale,
                               m.subsurfaceColor, m.subsurfaceRadius, m.shaderBlockID, m.hairBetaM, m.hairBetaN,
                               m.hairAlpha);
                    break;
                }
            case Section::Textures:
                {
                    auto& texture = s.textures[i];
                    DOC_VALUES(texture.name, texture.opaqueAlpha);
                    OptionalSource(a, texture.assetID, texture.sourceRevision);
                    if (!texture.assetID.empty())
                        OptionalSource(a, texture.part);
                    break;
                }
            case Section::Meshes:
                {
                    auto& mesh = s.meshes[i];
                    DOC_VALUES(mesh.node, mesh.skin);
                    OptionalSource(a, mesh.assetID, mesh.part, mesh.geometryRevision);
                    break;
                }
            case Section::Instances:
                {
                    auto& v = s.instances[i];
                    DOC_VALUES(v.node, v.mesh, v.material, v.motionID);
                    break;
                }
            case Section::Volumes:
                {
                    auto& v = s.volumes[i];
                    DOC_VALUES(v.node, v.source, v.grid, v.maxResolution, v.bakedGrid);
                    a.group("grids", [&] { a.list(v.grids, [&](auto& grid) { a(grid); }); });
                    auto& m = v.medium;
                    DOC_VALUES(m.boundsMin, m.boundsMax, m.maxDensity, m.densityScale, m.albedo, m.anisotropy,
                               m.emissionColor);
                    break;
                }
            case Section::Cameras:
                {
                    auto& c = s.cameras[i];
                    auto& l = c.lens;
                    DOC_VALUES(c.node, c.fov, c.nearClip, c.projection, c.orthoHalfSize, c.farClip, l.dof, l.sensor,
                               l.fstop, l.focus, l.blades, l.bladeRotation, l.apertureRatio);
                    break;
                }
            case Section::Lights:
                {
                    auto& item = s.lights[i];
                    auto& l = item.light;
                    DOC_VALUES(item.node, l.flags, l.color, l.power, l.position, l.direction, l.params, l.dpdu, l.dpdv,
                               item.normalizePower, item.intensityScale);
                    break;
                }
            case Section::Clips:
                {
                    auto& c = s.clips[i];
                    DOC_VALUES(c.name, c.start, c.end);
                    a.group("channels",
                            [&]
                            {
                                a.list(c.channels,
                                       [&](Channel& ch)
                                       {
                                           a(ch.documentID, ch.node, ch.path, ch.interpolation);
                                           a.array(ch.times);
                                           a.array(ch.values);
                                       });
                            });
                    break;
                }
            case Section::Tracks:
                {
                    auto& t = s.tracks[i];
                    DOC_VALUES(t.name, t.mute);
                    a.group("strips",
                            [&]
                            {
                                a.list(t.strips,
                                       [&](Strip& v)
                                       {
                                           a(v.documentID, v.clip, v.start, v.end, v.clipStart, v.clipEnd, v.rate,
                                             v.influence, v.cyclic);
                                       });
                            });
                    break;
                }
            default:
                break;
            }
        }

#undef DOC_VALUES
        template <class Fn>
        void Collections(SceneData& s, Fn visit)
        {
            visit(Section::Nodes, s.nodes);
            visit(Section::Skins, s.skins);
            visit(Section::Materials, s.materialIDs);
            visit(Section::Textures, s.textures);
            visit(Section::Meshes, s.meshes);
            visit(Section::Instances, s.instances);
            visit(Section::Volumes, s.volumes);
            visit(Section::Cameras, s.cameras);
            visit(Section::Lights, s.lights);
            visit(Section::Clips, s.clips);
            visit(Section::Tracks, s.tracks);
            visit(Section::Components, s.components);
        }
        template <class T>
        uint64_t& Identity(T& item)
        {
            return item.documentID;
        }
        uint64_t& Identity(uint64_t& id) { return id; }

        std::vector<StringView> ChangedFields(Section section, DocumentRow const& before, DocumentRow const& after)
        {
            auto describe = [&](DocumentRow const& row)
            {
                SceneData one;
                Collections(one,
                            [&](Section s, auto& items)
                            {
                                if (s == section)
                                    items.resize(1);
                            });
                if (section == Section::Materials)
                {
                    one.materialNames.resize(1);
                    one.materials.resize(1);
                }
                std::vector<Reader::FieldBytes> fields;
                Reader reader{.bytes = row.values, .description = &fields};
                Transfer(reader, section, one, 0);
                return fields;
            };
            std::vector<StringView> result;
            if (before.values != after.values)
            {
                auto old = describe(before), fresh = describe(after);
                // Fields have schema order. Conditional tail fields can appear on deletion of a joint.
                for (size_t i = 0; i < std::max(old.size(), fresh.size()); ++i)
                {
                    if (i >= old.size() || i >= fresh.size() || !std::ranges::equal(old[i].second, fresh[i].second))
                        result.push_back(i < fresh.size() ? fresh[i].first : old[i].first);
                }
            }
            if (before.image != after.image)
                result.push_back("image");
            if (before.mesh != after.mesh)
                result.push_back("geometry");
            return result;
        }

        void Apply(DocumentImage& image, DocumentEdit const& edit, bool forward)
        {
            for (auto const& c : edit.changes)
            {
                auto& rows = image[size_t(c.section)];
                if (rows.size() <= c.index)
                    rows.resize(c.index + 1);
                rows[c.index] = forward ? c.after : c.before;
            }
            for (auto& rows : image)
                while (!rows.empty() && !rows.back())
                    rows.pop_back();
        }
    } // namespace

    void DocumentHistory::RemapForAppend(SceneData& scene)
    {
        std::unordered_map<uint64_t, uint64_t> ids;
        auto remap = [&](uint64_t& id)
        {
            if (!id)
                return;
            auto [it, inserted] = ids.try_emplace(id);
            if (inserted)
                it->second = AllocateID();
            id = it->second;
        };
        Collections(scene,
                    [&](Section, auto& items)
                    {
                        for (auto& item : items)
                            remap(Identity(item));
                    });
        for (auto& clip : scene.clips)
            for (auto& ch : clip.channels)
                remap(ch.documentID);
        for (auto& track : scene.tracks)
            for (auto& strip : track.strips)
                remap(strip.documentID);
        for (auto& c : scene.components)
        {
            remap(c.owner);
            for (auto& f : c.fields)
                remap(f.target);
        }
    }

    void CaptureDocument(SceneData& scene, uint64_t& nextID, DocumentImage& image, SectionMask fields)
    {
        auto identify = [&](uint64_t& id)
        {
            if (!id)
                id = nextID++;
            else
                nextID = std::max(nextID, id + 1);
        };
        std::vector<bool> active;
        if (fields & Fields(Section::Nodes))
        {
            active.resize(scene.nodes.size());
            for (int node : scene.order)
                active[node] = true;
        }
        auto record = [&](Section section, size_t i, uint64_t id)
        {
            DocumentRow row{.id = id};
            Writer writer{row.values};
            Transfer(writer, section, scene, i, section == Section::Nodes && !active[i]);
            switch (section)
            {
            case Section::Settings:
                row.image = scene.environmentMap;
                break;
            case Section::Textures:
                row.image = scene.textures[i].image;
                break;
            case Section::Volumes:
                row.image = scene.volumes[i].density;
                break;
            case Section::Meshes:
                row.mesh = scene.meshes[i].source;
                break;
            default:
                break;
            }
            auto& slot = image[size_t(section)][i];
            if (!slot || *slot != row)
                slot = std::make_shared<DocumentRow>(std::move(row));
        };
        for (Section section : {Section::Settings, Section::Order})
            if (fields & Fields(section))
            {
                image[size_t(section)].resize(1);
                record(section, 0, 0);
            }
        scene.materialIDs.resize(scene.materials.size());
        Collections(scene,
                    [&](Section section, auto& items)
                    {
                        if (!(fields & Fields(section)))
                            return;
                        image[size_t(section)].resize(items.size());
                        for (size_t i = 0; i < items.size(); ++i)
                        {
                            auto& item = items[i];
                            identify(Identity(item));
                            if constexpr (std::is_same_v<decltype(item), Clip&>)
                                for (auto& ch : item.channels)
                                    identify(ch.documentID);
                            if constexpr (std::is_same_v<decltype(item), Track&>)
                                for (auto& strip : item.strips)
                                    identify(strip.documentID);
                            record(section, i, Identity(item));
                        }
                    });
    }

    bool DecodeDocument(DocumentImage const& image, SceneData& scene)
    {
        bool valid = true;
        auto read = [&](Section section, size_t i)
        {
            auto const& row = *image[size_t(section)][i];
            DocumentIO::Reader reader{row.values};
            Transfer(reader, section, scene, i);
            valid &= reader.Done();
            switch (section)
            {
            case Section::Settings:
                scene.environmentMap = std::const_pointer_cast<FTexture>(row.image);
                break;
            case Section::Textures:
                scene.textures[i].image = row.image;
                valid &= bool(row.image);
                break;
            case Section::Volumes:
                scene.volumes[i].density = row.image;
                valid &= bool(row.image);
                break;
            case Section::Meshes:
                scene.meshes[i].source = row.mesh;
                valid &= bool(row.mesh);
                break;
            default:
                break;
            }
        };
        for (Section section : {Section::Settings, Section::Order})
        {
            if (image[size_t(section)].size() != 1)
                return false;
            read(section, 0);
        }
        Collections(scene,
                    [&](Section section, auto& items)
                    {
                        auto const& rows = image[size_t(section)];
                        items.resize(rows.size());
                        if (section == Section::Materials)
                        {
                            scene.materials.resize(rows.size());
                            scene.materialNames.resize(rows.size());
                        }
                        for (size_t i = 0; valid && i < items.size(); ++i)
                        {
                            Identity(items[i]) = rows[i]->id;
                            read(section, i);
                        }
                    });
        for (auto const& item : scene.instances)
            scene.nextMotionID = std::max(scene.nextMotionID, item.motionID + 1);
        return valid;
    }

    bool ApplyPropertyEdit(SceneData& scene, DocumentEdit const& edit, bool forward)
    {
        for (auto const& c : edit.changes)
        {
            if (!c.before || !c.after || c.before->id != c.after->id || c.before->image != c.after->image)
                return false;
            switch (c.section)
            {
            case Section::Settings:
            case Section::Nodes:
            case Section::Lights:
            case Section::Cameras:
            case Section::Materials:
            case Section::Volumes:
            case Section::Tracks:
            case Section::Components:
                break;
            default:
                return false;
            }
        }
        for (auto const& c : edit.changes)
        {
            Reader reader{(forward ? c.after : c.before)->values};
            if (c.section == Section::Tracks)
                scene.tracks[c.index].strips.clear();
            if (c.section == Section::Volumes)
                scene.volumes[c.index].grids.clear();
            if (c.section == Section::Components)
                scene.components[c.index].fields.clear();
            Transfer(reader, c.section, scene, c.index);
            CHECK(reader.Done());
        }
        return true;
    }

    void DocumentHistory::Reset(SceneData& scene)
    {
        entries.clear();
        current = {};
        cursor = saved = 0;
        nextID = nextRevision = 1;
        // A deleted target may only survive as a binding. Never recycle that ID on reopen.
        for (auto const& c : scene.components)
            for (auto const& f : c.fields)
                nextID = std::max(nextID, f.target + 1);
        CaptureDocument(scene, nextID, current, allFields);
    }
    bool DocumentHistory::Commit(SceneData& scene, String label, SectionMask fields)
    {
        DocumentImage after;
        for (size_t k = 0; k < after.size(); ++k)
            if (fields & Fields(Section(k)))
                after[k] = current[k];
        CaptureDocument(scene, nextID, after, fields);
        DocumentEdit edit{.label = std::move(label)};
        for (size_t k = 0; k < current.size(); ++k)
        {
            if (!(fields & Fields(Section(k))))
                continue;
            auto& old = current[k];
            auto& fresh = after[k];
            for (size_t i = 0; i < std::max(old.size(), fresh.size()); ++i)
            {
                RowPtr a = i < old.size() ? old[i] : nullptr;
                RowPtr b = i < fresh.size() ? fresh[i] : nullptr;
                if (a != b)
                {
                    auto& change = edit.changes.emplace_back(RecordChange{Section(k), i, a, b});
                    if (a && b && a->id == b->id)
                        change.fields = ChangedFields(Section(k), *a, *b);
                }
            }
            old.swap(fresh);
        }
        if (edit.changes.empty())
            return false;
        entries.resize(cursor);
        edit.revision = nextRevision++;
        entries.push_back(std::move(edit));
        ++cursor;
        if (changed)
            changed(entries.back(), ChangeOrigin::Edit);
        return true;
    }
    DocumentEdit const* DocumentHistory::Step(bool redo) const
    {
        if (redo)
            return cursor < entries.size() ? &entries[cursor] : nullptr;
        return cursor ? &entries[cursor - 1] : nullptr;
    }
    DocumentImage DocumentHistory::Destination(bool redo) const
    {
        auto result = current;
        if (auto* step = Step(redo))
            Apply(result, *step, redo);
        return result;
    }
    void DocumentHistory::Accept(bool redo)
    {
        if (auto* step = Step(redo))
        {
            Apply(current, *step, redo);
            if (redo)
                ++cursor;
            else
                --cursor;
            if (changed)
                changed(*step, redo ? ChangeOrigin::Redo : ChangeOrigin::Undo);
        }
    }
} // namespace Editor
