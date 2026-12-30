#include "Wave.hpp"
#include "DocumentTransfer.hpp"
#include "ProjectLibrary.hpp"

namespace Editor
{
    namespace
    {
        using namespace DocumentIO;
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

        Vector<StringView> ChangedFields(Section section, DocumentRow const& before, DocumentRow const& after)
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
                Vector<Reader::FieldBytes> fields(GLOBAL_ALLOC);
                Reader reader{.bytes = row.values, .description = &fields};
                Transfer(reader, section, one, 0);
                return fields;
            };
            Vector<StringView> result(GLOBAL_ALLOC);
            if (before.values != after.values)
            {
                auto old = describe(before), fresh = describe(after);
                for (size_t i = 0; i < std::max(old.size(), fresh.size()); ++i)
                {
                    if (i >= old.size() || i >= fresh.size() || !std::ranges::equal(old[i].second, fresh[i].second))
                        result.push_back(i < fresh.size() ? fresh[i].first : old[i].first);
                }
            }
            if (before.image != after.image)
                result.push_back("image");
            if (before.probes != after.probes || before.probeRegions != after.probeRegions) result.push_back("diffuse probes");
            if (before.lightmap != after.lightmap) result.push_back("lightmap");
            if (before.renderSettings != after.renderSettings) result.push_back("render settings");
            if (before.mesh != after.mesh)
                result.push_back("geometry");
            return result;
        }

        void RecordDiff(DocumentEdit& edit, Section section, size_t index, RowPtr const& before, RowPtr const& after)
        {
            if (before == after)
                return;
            auto& change = edit.changes.emplace_back(RecordChange{section, index, before, after});
            if (before && after && before->id == after->id)
                change.fields = ChangedFields(section, *before, *after);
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

    void DocumentHistory::EmbedHistoricalAssets(ProjectLibrary const& library)
    {
        // A portable Save As releases its project catalog. Undo may still restore earlier attachments.
        HashMap<RowPtr, RowPtr> converted(GLOBAL_ALLOC);
        Map<String, Pair<String, String>> sources(GLOBAL_ALLOC);
        auto embed = [&](RowPtr& row)
        {
            if (!row)
                return;
            auto [it, added] = converted.emplace(row, row);
            if (added)
            {
                SceneData scratch;
                auto& c = scratch.components.emplace_back();
                Reader r{row->values};
                Transfer(r, Section::Components, scratch, 0);
                if (!r.Done()) return;
                bool embedded = false;
                String error;
                if (c.type == "AudioPlayer")
                {
                    auto* clip = AudioClipField(c);
                    embedded = clip && !clip->text.empty() && EmbedAudio(c, &library, error);
                }
                else if (c.type == "LuaBehaviour" && !c.scriptAsset.empty())
                {
                    auto [src, unread] = sources.try_emplace(c.scriptAsset);
                    auto& [name, source] = src->second;
                    if (unread && !library.ReadScript(c.scriptAsset, name, source, error))
                        name.clear();
                    if (!name.empty())
                    {
                        c.scriptName = name;
                        c.scriptSource = source;
                        c.scriptAsset.clear();
                        embedded = true;
                    }
                }
                if (embedded)
                {
                    auto local = ConstructShared<DocumentRow>(GLOBAL_ALLOC);
                    local->id = row->id;
                    Writer w{local->values};
                    Transfer(w, Section::Components, scratch, 0);
                    it->second = std::move(local);
                }
            }
            row = it->second;
        };
        for (auto& row : current[size_t(Section::Components)])
            embed(row);
        for (auto& entry : entries)
            for (auto& change : entry.changes)
                if (change.section == Section::Components)
                {
                    embed(change.before);
                    embed(change.after);
                }
    }

    static uint64_t NextSceneID(SceneData& scene)
    {
        uint64_t next = 1;
        auto reserve = [&](uint64_t id) { next = std::max(next, id + 1); };
        Collections(scene,
                    [&](Section, auto& items)
                    {
                        for (auto& item : items)
                            reserve(Identity(item));
                    });
        // A deleted target may only survive as a binding. Never recycle that ID on reopen.
        for (auto& c : scene.components)
        {
            reserve(c.timeline.sequence);
            for (auto& k : c.mixer.constraints)
            {
                reserve(k.joint);
                reserve(k.target);
                reserve(k.pole);
            }
            for (auto& n : c.mixer.tree)
                reserve(n.clip);
            for (auto& l : c.mixer.layers)
            {
                reserve(l.clip);
                for (auto& b : l.mask)
                    reserve(b.bone);
            }
            for (auto& b : c.bones)
            {
                reserve(b.source);
                reserve(b.target);
            }
            for (auto& slot : c.timeline.slots)
            {
                reserve(slot.source);
                reserve(slot.target);
            }
            for (auto& f : c.fields)
                reserve(f.target);
        }
        for (auto& c : scene.clips)
            for (auto& ch : c.channels)
                reserve(ch.documentID);
        for (auto& t : scene.tracks)
        {
            reserve(t.sequence);
            for (auto& b : t.data.bindings)
            {
                reserve(b.player);
                reserve(b.target);
            }
            for (auto& s : t.strips)
                reserve(s.documentID);
        }
        return next;
    }

    // Run only at import/open boundaries. Undo snapshots already contain the authored players.
    void SceneData::MigrateTimeline()
    {
        if (std::ranges::none_of(tracks, [](auto const& t) { return !t.sequence; }))
            return;
        uint64_t next = NextSceneID(*this);
        uint64_t owner = 0;
        for (int i : order)
            if (nodes[i].parent < 0 &&
                std::ranges::none_of(
                    components, [&](auto& c) { return c.owner == nodes[i].documentID && c.type == "Timeline"; }))
            {
                owner = nodes[i].documentID;
                break;
            }
        if (!owner)
        {
            owner = next++;
            order.push_back(int(nodes.size()));
            nodes.push_back({.name = "Timeline", .documentID = owner});
        }
        auto& player = components.emplace_back();
        player.type = "Timeline";
        player.owner = owner;
        player.documentID = next++;
        player.timeline.sequence = next;
        for (auto& t : tracks)
            if (!t.sequence)
                t.sequence = next;
    }

    void SceneData::MigrateArmatures(bool placement)
    {
        if (skins.empty())
            return;
        uint64_t next = NextSceneID(*this);
        Vector<bool> upgrade(skins.size(), false, GLOBAL_ALLOC);
        for (size_t i = 0; i < skins.size(); ++i)
        {
            auto& skin = skins[i];
            if (!placement && skin.root >= 0)
                continue; // An explicitly removed component must stay removed on reopen.
            if (skin.joints.empty())
                continue;
            auto common = [&](int root)
            {
                for (int joint : skin.joints)
                {
                    int n = joint;
                    size_t remaining = nodes.size();
                    while (size_t(n) < nodes.size() && n != root && remaining--)
                        n = nodes[n].parent;
                    if (n != root)
                        return false;
                }
                return true;
            };
            if (skin.root < 0 || !common(skin.root))
            {
                skin.root = skin.joints.front();
                size_t remaining = nodes.size();
                while (size_t(skin.root) < nodes.size() && !common(skin.root) && remaining)
                {
                    --remaining;
                    skin.root = nodes[skin.root].parent;
                }
                if (!remaining || size_t(skin.root) >= nodes.size())
                    skin.root = -1;
            }
            upgrade[i] = skin.root >= 0;
        }
        HashSet<uint64_t> owners(GLOBAL_ALLOC);
        for (auto& c : components)
            if (c.type == "Armature")
                owners.insert(c.owner);
        for (auto& mesh : meshes)
        {
            if (mesh.skin < 0 || !upgrade[mesh.skin])
                continue;
            auto owner = nodes[mesh.node].documentID;
            if (owners.insert(owner).second)
            {
                auto& c = components.emplace_back(DefaultArmature(owner));
                c.documentID = next++;
            }
        }
        MigrateAnimators();
        for (auto& c : components)
            if (c.type == "Animator" && !c.documentID)
                c.documentID = next++;
        ResolveArmatures();
    }

    ScriptComponent AnimatorComponent()
    {
        return {.type = "Animator",
                .fields = Vector<ScriptField>(
                    {{.name = "clip", .type = ScriptFieldType::Clip},
                     {.name = "autoplay", .type = ScriptFieldType::Boolean, .boolean = true},
                     {.name = "loop", .type = ScriptFieldType::Boolean, .boolean = true},
                     {.name = "speed", .type = ScriptFieldType::Number, .number = 1}},
                    GLOBAL_ALLOC)};
    }

    void SceneData::MigrateAnimators()
    {
        if (skins.empty() || clips.empty())
            return;
        Vector<bool> keyed(nodes.size(), false, GLOBAL_ALLOC), live(nodes.size(), false, GLOBAL_ALLOC);
        for (auto& clip : clips)
            for (auto& channel : clip.channels)
                keyed[channel.node] = true;
        for (int i : order)
            live[i] = true;
        HashSet<uint64_t> owners(GLOBAL_ALLOC);
        for (auto& c : components)
            if (c.type == "Animator")
                owners.insert(c.owner);

        // Prefer the character container above the skeleton. Sibling rigs under a common
        // scene node keep separate clocks. Several skins may share the same skeleton.
        HashMap<int, int> branches(GLOBAL_ALLOC);
        for (auto& skin : skins)
            if (skin.root >= 0)
            {
                int parent = nodes[skin.root].parent;
                auto [it, added] = branches.emplace(parent, skin.root);
                if (!added && it->second != skin.root)
                    it->second = -1;
            }
        for (auto& skin : skins)
        {
            int root = skin.root;
            if (skin.animatorRoot >= 0 || root < 0 || !live[root])
                continue;
            int parent = nodes[root].parent;
            if (nodes[root].joint && parent >= 0 && !nodes[parent].joint && branches[parent] == root &&
                nodes[parent].instanceRoot == nodes[root].instanceRoot)
                root = parent;
            if (!keyed[root] && !keyed[skin.root] &&
                std::ranges::none_of(skin.joints, [&](int joint) { return keyed[joint]; }))
                continue;
            for (int n = skin.root; n >= 0; n = nodes[n].parent)
                if (owners.contains(nodes[n].documentID))
                {
                    root = n;
                    break;
                }
            skin.animatorRoot = root;
            if (owners.insert(nodes[root].documentID).second)
            {
                auto& c = components.emplace_back(AnimatorComponent());
                c.owner = nodes[root].documentID;
            }
        }
    }

    void DocumentHistory::RemapForAppend(SceneData& scene)
    {
        HashMap<uint64_t, uint64_t> ids(GLOBAL_ALLOC);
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
        remap(scene.probeSunNodeID);
        remap(scene.mainLightID);
        for (auto& node : scene.nodes)
            remap(node.instanceRoot);
        for (auto& clip : scene.clips)
        {
            remap(clip.targetRoot);
            for (auto& ch : clip.channels)
                remap(ch.documentID);
        }
        for (auto& track : scene.tracks)
        {
            remap(track.sequence);
            for (auto& b : track.data.bindings)
            {
                remap(b.player);
                remap(b.target);
            }
            for (auto& strip : track.strips)
                remap(strip.documentID);
        }
        for (auto& c : scene.components)
        {
            remap(c.owner);
            for (auto& b : c.bones)
            {
                remap(b.source);
                remap(b.target);
            }
            remap(c.timeline.sequence);
            for (auto& k : c.mixer.constraints)
            {
                remap(k.joint);
                remap(k.target);
                remap(k.pole);
            }
            for (auto& n : c.mixer.tree)
                remap(n.clip);
            for (auto& l : c.mixer.layers)
            {
                remap(l.clip);
                for (auto& b : l.mask)
                    remap(b.bone);
            }
            for (auto& slot : c.timeline.slots)
            {
                remap(slot.source);
                remap(slot.target);
            }
            for (auto& f : c.fields)
                remap(f.target);
        }
    }

    static void CaptureRow(SceneData& scene, DocumentImage& image, Section section, size_t i, uint64_t id,
                           bool frozen = false)
    {
        auto& slot = image[size_t(section)][i];
        DocumentRow row{.id = id};
        if (section == Section::Nodes && slot)
            row.values.reserve(slot->values.size());
        Writer writer{row.values};
        Transfer(writer, section, scene, i, frozen);
        switch (section)
        {
        case Section::Settings:
            row.image = scene.environmentMap;
            row.probes = scene.probes;
            row.probeRegions = scene.probeRegions;
            row.lightmap = scene.lightmap;
            row.renderSettings = scene.renderSettings;
            break;
        case Section::Components:
            row.image = scene.components[i].reflection.capture;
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
        if (!slot || *slot != row)
            slot = ConstructShared<DocumentRow>(GLOBAL_ALLOC, std::move(row));
    }

    void CaptureDocument(SceneData& scene, uint64_t& nextID, DocumentImage& image, SectionMask fields)
    {
        // Imported or migrated components can already hold IDs above the history cursor.
        if (fields & (Fields(Section::Tracks) | Fields(Section::Components) | Fields(Section::Clips)))
            nextID = std::max(nextID, NextSceneID(scene));
        auto identify = [&](uint64_t& id)
        {
            if (!id)
                id = nextID++;
            else
                nextID = std::max(nextID, id + 1);
        };
        Vector<bool> active(GLOBAL_ALLOC);
        if (fields & Fields(Section::Nodes))
        {
            active.resize(scene.nodes.size(), false);
            for (int node : scene.order)
                active[node] = true;
        }
        for (Section section : {Section::Settings, Section::Order})
            if (fields & Fields(section))
            {
                image[size_t(section)].resize(1);
                CaptureRow(scene, image, section, 0, 0);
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
                            CaptureRow(scene, image, section, i, Identity(item), section == Section::Nodes && !active[i]);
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
                scene.probes = row.probes;
                scene.probeRegions = row.probeRegions;
                scene.lightmap = row.lightmap;
                valid &= scene.lightmap.Valid();
                scene.renderSettings = row.renderSettings;
                break;
            case Section::Components:
                scene.components[i].reflection.capture = row.image;
                valid &= !row.image || scene.components[i].type == "ReflectionProbe";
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
        if (valid)
        {
            scene.ShareClipKeys();
            scene.ResolveArmatures();
        }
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
            case Section::Instances:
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
            {
                scene.tracks[c.index].sequence = 0;
                scene.tracks[c.index].strips.clear();
                scene.tracks[c.index].data = {};
            }
            if (c.section == Section::Volumes)
                scene.volumes[c.index].grids.clear();
            if (c.section == Section::Components)
            {
                scene.components[c.index].fields.clear();
                scene.components[c.index].bones.clear();
                scene.components[c.index].timeline = {};
                scene.components[c.index].mixer = {};
            }
            if (c.section == Section::Settings)
            {
                auto& settings = forward ? c.after : c.before;
                scene.probes = settings->probes;
                scene.probeRegions = settings->probeRegions;
                scene.lightmap = settings->lightmap;
                scene.renderSettings = settings->renderSettings;
            }
            Transfer(reader, c.section, scene, c.index);
            CHECK(reader.Done());
        }
        scene.ResolveArmatures();
        return true;
    }

    bool DocumentEdit::NeedsProbeSourceCheck(SceneData const& scene) const
    {
        Vector<bool> changedNodes(GLOBAL_ALLOC);
        for (auto const& change : changes)
        {
            switch (change.section)
            {
            case Section::Settings:
                // The settings row also holds the sky and baked fields. Editing a region's
                // placement or sampling parameters leaves those inputs untouched.
                if (!change.before || !change.after || change.before->values != change.after->values ||
                    change.before->image != change.after->image ||
                    change.before->lightmap.field != change.after->lightmap.field ||
                    change.before->probes.field != change.after->probes.field)
                    return true;
                break;
            case Section::Nodes:
                if (!change.before || !change.after || change.index >= scene.nodes.size())
                    return true;
                changedNodes.resize(scene.nodes.size(), false);
                changedNodes[change.index] = true;
                break;
            case Section::Cameras:
            case Section::Tracks:
            case Section::Components:
                break;
            default:
                return true;
            }
        }
        if (changedNodes.empty())
            return false;
        // Moving a probe owner can also move a mesh or light anywhere below it.
        auto affected = [&](auto const& item)
        {
            if (!item.contributeGI)
                return false;
            for (int i = item.node; i >= 0; i = scene.nodes[i].parent)
                if (changedNodes[i])
                    return true;
            return false;
        };
        return std::ranges::any_of(scene.instances, affected) || std::ranges::any_of(scene.lights, affected);
    }

    void DocumentHistory::Reset(SceneData& scene)
    {
        entries.clear();
        current = {};
        cursor = saved = 0;
        nextID = nextRevision = 1;
        CaptureDocument(scene, nextID, current, allFields);
        scene.ResolveArmatures();
    }
    bool DocumentHistory::Commit(SceneData& scene, String label, SectionMask fields)
    {
        DocumentImage after;
        for (size_t k = 0; k < after.size(); ++k)
            if (fields & Fields(Section(k)))
                after[k] = current[k];
        CaptureDocument(scene, nextID, after, fields);
        if (fields &
            (Fields(Section::Components) | Fields(Section::Meshes) | Fields(Section::Skins) | Fields(Section::Order)))
            scene.ResolveArmatures();
        DocumentEdit edit{.label = std::move(label)};
        for (size_t k = 0; k < current.size(); ++k)
        {
            if (!(fields & Fields(Section(k))))
                continue;
            auto& old = current[k];
            auto& fresh = after[k];
            for (size_t i = 0; i < std::max(old.size(), fresh.size()); ++i)
                RecordDiff(edit, Section(k), i, i < old.size() ? old[i] : nullptr, i < fresh.size() ? fresh[i] : nullptr);
            old.swap(fresh);
        }
        return Push(std::move(edit));
    }

    bool DocumentHistory::CommitTransforms(SceneData& scene, String label, Span<const int> nodes)
    {
        auto& rows = current[size_t(Section::Nodes)];
        auto stale = [&](int i)
        {
            return size_t(i) >= rows.size() || !rows[i] || rows[i]->id != scene.nodes[i].documentID;
        };
        if (rows.size() != scene.nodes.size() || std::ranges::any_of(nodes, stale))
            return Commit(scene, std::move(label), allFields);

        DocumentEdit edit{.label = std::move(label)};
        for (int i : nodes)
        {
            auto before = rows[i];
            CaptureRow(scene, current, Section::Nodes, i, before->id);
            RecordDiff(edit, Section::Nodes, i, before, rows[i]);
        }
        return Push(std::move(edit));
    }

    bool DocumentHistory::Push(DocumentEdit&& edit)
    {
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
