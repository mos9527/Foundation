#include "ProjectLibrary.hpp"

namespace Editor
{
    void SceneData::ShareClipKeys()
    {
        // Appends, history restores and cooked loads can decode the same take independently.
        // Compare actual bytes so two revisions of the same take can coexist during edits.
        auto bytes = [](auto const& values)
        {
            return StringView(reinterpret_cast<char const*>(values.data()),
                              values.size() * sizeof(values.front()));
        };
        Map<Pair<StringView, StringView>, SharedPtr<const ChannelKeys>> pool(GLOBAL_ALLOC);
        for (auto& clip : clips)
            for (auto& ch : clip.channels)
                if (ch.keys && !ch.keys->times.empty() && !ch.keys->values.empty())
                {
                    auto key = Pair{bytes(ch.keys->times), bytes(ch.keys->values)};
                    ch.keys = pool.try_emplace(key, ch.keys).first->second;
                }
    }

    namespace
    {
        // Match one segment at a time. Slashes in node names are ordinary characters.
        using Children = Map<Pair<int, String>, int>;
        void Index(Children& children, int parent, String const& key, int node)
        {
            auto [it, inserted] = children.emplace(Pair{parent, key}, node);
            if (!inserted)
                it->second = -2;
        }

        bool Resolve(SceneData const& scene, SceneData const& model, Clip& binding, String& error)
        {
            auto take = std::ranges::find(model.clips, binding.part, &Clip::part);
            if (binding.part.empty() || take == model.clips.end() || take->assetID != binding.assetID ||
                take->channels.empty())
            {
                error = Format("Missing or ambiguous take '{}'. Relink it in Assets.", binding.name);
                return false;
            }
            auto anchor = std::ranges::find_if(scene.order,
                                               [&](int i) { return scene.nodes[i].documentID == binding.targetRoot; });
            if (!binding.targetRoot || anchor == scene.order.end())
            {
                error = "The target instance is missing. Select a hierarchy root.";
                return false;
            }
            auto const& root = scene.nodes[*anchor];
            const bool placement = root.instanceRoot == binding.targetRoot;
            Children names(GLOBAL_ALLOC), provenance(GLOBAL_ALLOC), sourceNames(GLOBAL_ALLOC);
            Vector<bool> included(scene.nodes.size(), false, GLOBAL_ALLOC);
            for (int i : scene.order)
            {
                auto const& node = scene.nodes[i];
                int parent = node.parent;
                bool inside = parent >= 0 && included[parent];
                if (placement ? node.instanceRoot != binding.targetRoot : (i != *anchor && !inside))
                    continue;
                included[i] = true;
                if (!inside)
                    parent = -1;
                Index(names, parent, node.assetID.empty() ? node.name : node.sourceName, i);
                if (node.assetID == take->assetID)
                    Index(provenance, parent, node.sourceKey, i);
            }
            for (int i : model.order)
            {
                auto const& node = model.nodes[i];
                Index(sourceNames, node.parent, node.sourceName, i);
            }
            // The previously resolved node and property identify a channel across sampler reordering.
            Map<Pair<int, ChannelPath>, uint64_t> previous(GLOBAL_ALLOC);
            for (auto const& ch : binding.channels)
                previous.emplace(Pair{ch.node, ch.path}, ch.documentID);
            Vector<Channel> channels{GLOBAL_ALLOC};
            Set<Pair<int, ChannelPath>> mapped(GLOBAL_ALLOC);
            Vector<int> path(GLOBAL_ALLOC);
            for (auto const& ch : take->channels)
            {
                path.clear();
                for (int i = ch.node; i >= 0; i = model.nodes[i].parent)
                    path.push_back(i);
                int parent = -1;
                for (auto it = path.rbegin(); it != path.rend(); ++it)
                {
                    auto const& src = model.nodes[*it];
                    auto exact = provenance.find({parent, src.sourceKey});
                    int match = -1;
                    if (exact != provenance.end())
                        match = exact->second;
                    else if (!src.sourceName.empty() &&
                             !(root.assetID == take->assetID && src.sourceKey.starts_with("id:")))
                    {
                        auto found = names.find({parent, src.sourceName});
                        if (found != names.end())
                            match = sourceNames.at({src.parent, src.sourceName}) < 0 ? -2 : found->second;
                    }
                    if (match < 0 || (src.joint && !scene.nodes[match].joint))
                    {
                        if (binding.filtered && match == -1)
                        {
                            parent = -1;
                            break;
                        }
                        error = Format("{} target '{}' in '{}' for take '{}'.",
                                       match == -2       ? "Ambiguous"
                                           : match == -1 ? "Missing"
                                                         : "Incompatible joint",
                                       src.name, root.name, take->name);
                        return false;
                    }
                    parent = match;
                }
                if (parent < 0)
                    continue;
                if (ch.path == ChannelPath::Weights &&
                    !std::ranges::equal(model.nodes[ch.node].shapeKeys, scene.nodes[parent].shapeKeys,
                                        {}, &ShapeKey::name, &ShapeKey::name))
                {
                    error = Format("Incompatible shape keys on '{}' for take '{}'.", scene.nodes[parent].name, take->name);
                    return false;
                }
                auto key = Pair{parent, ch.path};
                if (!mapped.insert(key).second)
                {
                    error = Format("Multiple channels target the same property on '{}'.", scene.nodes[parent].name);
                    return false;
                }
                auto& resolved = channels.emplace_back(ch);
                resolved.node = parent;
                resolved.documentID = previous.contains(key) ? previous.at(key) : 0;
            }
            if (channels.empty() ||
                (binding.filtered &&
                 !std::ranges::all_of(previous, [&](auto const& old) { return mapped.contains(old.first); })))
            {
                error = Format("Missing targets for '{}' in '{}'.", take->name, root.name);
                return false;
            }
            binding.name = take->name;
            binding.start = take->start;
            binding.end = take->end;
            binding.channels = std::move(channels);
            binding.issue.clear();
            return true;
        }
    } // namespace

    bool ProjectLibrary::BindClip(SceneData& scene, SceneData const& model, String const& part, uint64_t root,
                                  uint64_t replace, String& error)
    {
        auto take = std::ranges::find(model.clips, part, &Clip::part);
        if (part.empty() || take == model.clips.end() || take->assetID.empty())
        {
            error = "This take is no longer available. Refresh Assets and choose another.";
            return false;
        }
        auto existing = std::ranges::find(scene.clips, replace, &Clip::documentID);
        if (replace && existing == scene.clips.end())
        {
            error = "The binding to relink no longer exists.";
            return false;
        }
        for (auto const& clip : scene.clips)
            if (clip.targetRoot == root && clip.assetID == take->assetID && clip.part == part &&
                (!replace || clip.documentID != replace))
            {
                error = "This take is already bound to that instance.";
                return false;
            }
        Clip binding;
        if (replace)
            binding = *existing;
        binding.assetID = take->assetID;
        binding.part = part;
        binding.targetRoot = root;
        binding.filtered = false;
        if (!Resolve(scene, model, binding, error))
            return false;
        if (replace)
            *existing = std::move(binding);
        else
            scene.clips.push_back(std::move(binding));
        scene.ShareClipKeys();
        scene.MigrateAnimators();
        return true;
    }

    bool ProjectLibrary::DropClip(SceneData& scene, SceneData const& model, String const& part, ClipDrop drop,
                                  DocumentHistory& history, String& error)
    {
        auto* player = scene.Player(drop.player);
        auto track = std::ranges::find(scene.tracks, drop.track, &Track::documentID);
        auto take = std::ranges::find(model.clips, part, &Clip::part);
        if (!player || track == scene.tracks.end() || track->sequence != player->timeline.sequence ||
            !track->data.type.empty() || take == model.clips.end() ||
            std::ranges::find(scene.nodes, drop.root, &Node::documentID) == scene.nodes.end())
        {
            error = "The Timeline player, track, clip or target no longer exists.";
            return false;
        }
        auto matches = [&](Clip const& c) { return c.assetID == take->assetID && c.part == part; };
        auto found =
            std::ranges::find_if(scene.clips, [&](auto& c) { return matches(c) && c.targetRoot == drop.root; });
        bool create = found == scene.clips.end();
        auto& source = create ? *take : *found;
        float end = drop.start + (source.end - source.start);
        if (!source.issue.empty() || !std::isfinite(end) || drop.start < 0 || end <= drop.start)
        {
            error = "Resolve the clip binding and choose a take with a positive duration.";
            return false;
        }
        int bound = int(found - scene.clips.begin());
        if (create)
        {
            if (!BindClip(scene, model, part, drop.root, 0, error))
                return false;
            scene.clips.back().documentID = history.AllocateID();
            player = scene.Player(drop.player); // The new binding can append a rig component.
        }

        // Prefer the original slot when dropping through another player's override.
        int slot = bound;
        for (auto& strip : track->strips)
        {
            int resolved = scene.BoundClip(*player, strip.clip);
            if (resolved == bound || (resolved < 0 && matches(scene.clips[strip.clip])))
            {
                slot = strip.clip;
                break;
            }
        }
        auto id = scene.clips[slot].documentID;
        if (scene.BoundClip(*player, slot) != bound)
        {
            auto& settings = std::ranges::find(scene.components, drop.player, &ScriptComponent::documentID)->timeline;
            std::erase_if(settings.slots, [&](auto& s) { return s.source == id; });
            settings.slots.push_back({id, scene.clips[bound].documentID});
        }
        // An original player can still use implicit source bindings. A new slot added through
        // a different player must not silently send that original player to the dropped rig.
        bool newSlot =
            std::ranges::none_of(scene.tracks,
                                 [&](auto& lane)
                                 {
                                     return lane.sequence == track->sequence &&
                                         std::ranges::find(lane.strips, slot, &Strip::clip) != lane.strips.end();
                                 });
        if (newSlot)
            for (auto& other : scene.components)
            {
                auto& p = other.timeline;
                if (other.type != "Timeline" || p.sequence != track->sequence || other.documentID == drop.player ||
                    p.bindOwner || std::ranges::find(p.slots, id, &TimelineSlot::source) != p.slots.end())
                    continue;
                auto node = std::ranges::find(scene.nodes, other.owner, &Node::documentID);
                uint64_t root = node != scene.nodes.end() && node->instanceRoot ? node->instanceRoot : other.owner;
                if (!track->strips.empty())
                {
                    int prior = scene.BoundClip(other, track->strips.front().clip);
                    root = prior < 0 ? 0 : scene.clips[prior].targetRoot;
                    for (auto& strip : track->strips)
                    {
                        int resolved = scene.BoundClip(other, strip.clip);
                        if (resolved < 0 || scene.clips[resolved].targetRoot != root)
                            root = 0;
                    }
                }
                if (root != drop.root)
                {
                    auto match = std::ranges::find_if(scene.clips, [&](auto& c)
                                                      { return root && matches(c) && c.targetRoot == root; });
                    p.slots.push_back({id, match == scene.clips.end() ? 0 : match->documentID});
                }
            }
        auto& clip = scene.clips[bound];
        track->strips.push_back(
            {.clip = slot, .start = drop.start, .end = end, .clipStart = clip.start, .clipEnd = clip.end});
        history.Commit(scene, "Drop Animation Clip",
                       Fields(Section::Tracks) | Fields(Section::Clips) | Fields(Section::Components) |
                           Fields(Section::Skins));
        return true;
    }

    bool ProjectLibrary::RefreshClips(SceneData& scene, SceneData const& model, String const& id)
    {
        bool changed = false;
        for (auto& binding : scene.clips)
        {
            if (binding.assetID != id || !binding.targetRoot)
                continue;
            String error;
            if (!Resolve(scene, model, binding, error))
            {
                binding.channels.clear();
                binding.issue = std::move(error);
                LOG(Editor, LogWarn, "{}", binding.issue);
            }
            changed = true;
        }
        return changed;
    }
} // namespace Editor
