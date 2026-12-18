#include "Scene.hpp"

namespace Editor
{
    namespace
    {
        const Skin* Source(const SceneData& scene, uint64_t owner)
        {
            for (auto& m : scene.meshes)
                if (m.skin >= 0 && scene.nodes[m.node].documentID == owner)
                    return &scene.skins[m.skin];
            return nullptr;
        }

        // Imported paths stay stable when users rename nodes in the hierarchy.
        const String& BoneName(const Node& node) { return node.assetID.empty() ? node.name : node.sourceName; }
    } // namespace

    ScriptComponent SceneData::DefaultArmature(uint64_t owner) const
    {
        auto* skin = Source(*this, owner);
        if (!skin || skin->root < 0)
            return {};
        return {.owner = owner,
                .type = "Armature",
                .fields = Vector<ScriptField>(
                    {{.name = "root", .type = ScriptFieldType::Node, .target = nodes[skin->root].documentID}},
                    GLOBAL_ALLOC)};
    }

    bool SceneData::BindArmature(ScriptComponent& c, uint64_t root, String& error) const
    {
        auto* skin = Source(*this, c.owner);
        if (!skin || skin->root < 0 || c.type != "Armature" || c.fields.size() != 1)
        {
            error = "Armature requires a skinned mesh with a common root.";
            return false;
        }
        auto target = std::ranges::find_if(order, [&](int i) { return nodes[i].documentID == root; });
        if (root && target == order.end())
        {
            error = "The selected root no longer exists.";
            return false;
        }
        Vector<BoneBinding> bones(GLOBAL_ALLOC);
        if (root && *target != skin->root)
        {
            // Match only paths used by the skin. Extra bones in the destination are harmless.
            auto& src = nodes[skin->root];
            auto& dst = nodes[*target];
            // Two placements of the same asset may have duplicate or unnamed siblings.
            const bool sameSource = !src.assetID.empty() && src.assetID == dst.assetID && !src.sourceKey.empty() &&
                src.sourceKey == dst.sourceKey;
            auto key = [&](const Node& node) -> const String&
            { return sameSource && node.assetID == src.assetID ? node.sourceKey : BoneName(node); };
            Map<Pair<int, String>, int> children(GLOBAL_ALLOC);
            for (int i : order)
            {
                auto [it, unique] = children.emplace(Pair{nodes[i].parent, key(nodes[i])}, i);
                if (!unique)
                    it->second = -1;
            }
            if (src.joint != dst.joint || (src.joint && (key(src).empty() || key(src) != key(dst))))
            {
                error = Format("Expected a matching root for '{}'.", src.name);
                return false;
            }
            HashMap<int, int> mapped({{skin->root, *target}}, 0, GLOBAL_ALLOC);
            Vector<int> path(GLOBAL_ALLOC);
            for (int joint : skin->joints)
            {
                path.clear();
                int n = joint;
                while (size_t(n) < nodes.size() && !mapped.contains(n) && path.size() < nodes.size())
                {
                    path.push_back(n);
                    n = nodes[n].parent;
                }
                if (!mapped.contains(n))
                {
                    error = "The source joint hierarchy has changed.";
                    return false;
                }
                int parent = mapped.at(n);
                for (auto it = path.rbegin(); it != path.rend(); ++it)
                {
                    auto& node = nodes[*it];
                    auto& name = key(node);
                    auto found = children.find({parent, name});
                    auto original = children.find({node.parent, name});
                    if (name.empty() || found == children.end() || found->second < 0 ||
                        (original != children.end() && original->second < 0) ||
                        node.joint != nodes[found->second].joint)
                    {
                        error = Format("Missing, ambiguous or incompatible bone '{}' under '{}'.", node.name,
                                       nodes[parent].name);
                        return false;
                    }
                    parent = found->second;
                    mapped.emplace(*it, parent);
                    bones.push_back({node.documentID, nodes[parent].documentID});
                }
            }
        }
        c.fields[0].target = root;
        c.bones = std::move(bones);
        c.armatureIssue.clear();
        return true;
    }

    int SceneData::AnimatorFor(int node) const
    {
        int slot = size_t(node) < poseSlots.size() ? poseSlots[node] : -1;
        return slot < 0 ? slot : animatorPose[slot].root;
    }

    void SceneData::ResolveAnimators()
    {
        animatorPose.clear();
        poseSlots.clear();
        HashSet<uint64_t> roots(GLOBAL_ALLOC);
        for (auto& c : components)
            if (c.type == "Animator")
                roots.insert(c.owner);
        if (roots.empty() && std::ranges::none_of(skins, [](auto& s) { return s.animatorRoot >= 0; }))
            return;
        poseSlots.assign(nodes.size(), -1);
        // Hierarchy order makes the nearest Animator the exclusive writer of each local pose.
        for (int i : order)
        {
            if (size_t(i) >= nodes.size())
                continue;
            int root = roots.contains(nodes[i].documentID) ? i : AnimatorFor(nodes[i].parent);
            if (root >= 0)
            {
                poseSlots[i] = int(animatorPose.size());
                animatorPose.push_back({root, i, {}, {}});
            }
        }
        // Removing the driver must not silently turn a Timeline rig into direct transform tracks.
        for (auto& skin : skins)
            if (skin.animatorRoot >= 0)
            {
                auto requireDriver = [&](int i)
                {
                    if (size_t(i) < poseSlots.size() && poseSlots[i] == -1)
                        poseSlots[i] = missingAnimator;
                };
                requireDriver(skin.animatorRoot);
                requireDriver(skin.root);
                for (int i : skin.joints)
                    requireDriver(i);
            }
    }

    // Resolve document IDs on structural changes. The hot skinning loop only indexes arrays.
    void SceneData::ResolveArmatures()
    {
        ResolveAnimators();
        ResolveIK();
        if (skins.empty())
            return;
        HashMap<uint64_t, int> live(GLOBAL_ALLOC);
        for (int i : order)
            if (size_t(i) < nodes.size())
                live.emplace(nodes[i].documentID, i);
        HashMap<uint64_t, ScriptComponent*> owners(GLOBAL_ALLOC);
        for (auto& c : components)
            if (c.type == "Armature")
            {
                c.armatureIssue.clear();
                c.armatureAnimator = -1;
                owners.emplace(c.owner, &c);
            }
        for (auto& mesh : meshes)
        {
            if (size_t(mesh.skin) >= skins.size() || size_t(mesh.node) >= nodes.size())
                continue;
            auto& skin = skins[mesh.skin];
            if (size_t(skin.root) >= nodes.size())
                continue;
            mesh.boundJoints.clear();
            mesh.detached = true;
            auto owner = owners.find(nodes[mesh.node].documentID);
            if (owner == owners.end() || owner->second->fields.empty())
                continue;
            auto& c = *owner->second;
            auto root = c.fields.front().target;
            if (!root)
                continue;
            auto target = live.find(root);
            if (target == live.end())
            {
                c.armatureIssue = Format("Missing root bone #{}.", root);
                continue;
            }
            if (nodes[target->second].joint != nodes[skin.root].joint)
            {
                c.armatureIssue = "Incompatible root bone.";
                continue;
            }
            bool original = target->second == skin.root;
            HashMap<uint64_t, int> mapped(GLOBAL_ALLOC);
            mapped.emplace(nodes[skin.root].documentID, target->second);
            for (auto& b : c.bones)
                if (auto it = live.find(b.target); it != live.end())
                    mapped.emplace(b.source, it->second);
            auto resolve = [&](int index)
            {
                if (size_t(index) >= nodes.size())
                    return -1;
                auto& table = original ? live : mapped;
                auto it = table.find(nodes[index].documentID);
                return it == table.end() ? -1 : it->second;
            };
            for (int joint : skin.joints)
            {
                int source = joint, dest = resolve(source);
                if (!original)
                    mesh.boundJoints.push_back(dest);
                // Check the complete chain, including non-joint transforms between bones.
                size_t remaining = nodes.size();
                while (source != skin.root && dest >= 0 && remaining--)
                {
                    if (nodes[source].joint != nodes[dest].joint)
                        break;
                    source = nodes[source].parent;
                    int parent = resolve(source);
                    if (parent < 0 || nodes[dest].parent != parent)
                        break;
                    dest = parent;
                }
                if (source != skin.root || dest != target->second)
                {
                    c.armatureIssue = "Missing bone or changed hierarchy. Choose a compatible root.";
                    break;
                }
            }
            mesh.detached = !c.armatureIssue.empty();
            if (!mesh.detached)
                c.armatureAnimator = AnimatorFor(target->second);
        }
    }
} // namespace Editor
