#include <map>
#include <set>
#include "ProjectLibrary.hpp"

namespace Editor
{
    void SceneData::ShareClipKeys()
    {
        // Appends, history restores and cooked loads can decode the same take independently.
        // Compare actual bytes so two revisions of the same take can coexist during edits.
        auto bytes = [](auto const& values)
        {
            return std::string_view(reinterpret_cast<char const*>(values.data()),
                                    values.size() * sizeof(values.front()));
        };
        std::map<std::pair<std::string_view, std::string_view>, SharedPtr<const ChannelKeys>> pool;
        for (auto& clip : clips)
            for (auto& ch : clip.channels)
                if (ch.keys && !ch.keys->times.empty() && !ch.keys->values.empty())
                {
                    auto key = std::pair{bytes(ch.keys->times), bytes(ch.keys->values)};
                    ch.keys = pool.try_emplace(key, ch.keys).first->second;
                }
    }

    namespace
    {
        // Match one segment at a time. Slashes in node names are ordinary characters.
        using Children = std::map<std::pair<int, String>, int>;
        void Index(Children& children, int parent, String const& key, int node)
        {
            auto [it, inserted] = children.emplace(std::pair{parent, key}, node);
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
            Children names, provenance, sourceNames;
            std::vector<bool> included(scene.nodes.size());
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
            std::map<std::pair<int, ChannelPath>, uint64_t> previous;
            for (auto const& ch : binding.channels)
                previous.emplace(std::pair{ch.node, ch.path}, ch.documentID);
            Vector<Channel> channels{GLOBAL_ALLOC};
            std::set<std::pair<int, ChannelPath>> mapped;
            std::vector<int> path;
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
                auto key = std::pair{parent, ch.path};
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
