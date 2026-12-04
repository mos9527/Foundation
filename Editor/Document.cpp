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

    void DocumentHistory::EmbedHistoricalScripts(ProjectLibrary const& library)
    {
        // A portable Save As releases its project catalog. Undo may still restore earlier attachments.
        std::unordered_map<RowPtr, RowPtr> converted;
        std::map<String, std::pair<String, String>> sources;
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
                if (r.Done() && c.type == "LuaBehaviour" && !c.scriptAsset.empty())
                {
                    auto [src, unread] = sources.try_emplace(c.scriptAsset);
                    auto& [name, source] = src->second;
                    String error;
                    if (unread && !library.ReadScript(c.scriptAsset, name, source, error))
                        name.clear();
                    if (!name.empty())
                    {
                        c.scriptName = name;
                        c.scriptSource = source;
                        c.scriptAsset.clear();
                        auto local = std::make_shared<DocumentRow>();
                        local->id = row->id;
                        Writer w{local->values};
                        Transfer(w, Section::Components, scratch, 0);
                        it->second = std::move(local);
                    }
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
