#include "Scene.hpp"
#include "ViewLUTs.hpp"
#include <Core/Hash.hpp>
#include <algorithm>
#include <cmath>
#include <glm/gtx/matrix_decompose.hpp>
#include <glm/gtx/quaternion.hpp>

namespace Editor
{
    Scene::Scene(RHIDevice* device, JobSystem* jobs) :
        gpu(ConstructUnique<GPUScene>(GLOBAL_ALLOC, device, jobs, GLOBAL_ALLOC, GPUSceneDesc{}))
    {
        gpu->GetTexture3DPool()->ReserveAfterGPUCompletion(Required3DBindings());
    }

    uint32_t Scene::Required3DBindings() const
    {
        // LUTs upload lazily. Reserve their slots before the camera graphs bind the descriptor layout.
        const uint32_t remaining = kViewLUTSdrCount + kViewLUTHdrCount - uint32_t(viewLUTs.size());
        return gpu->GetTexture3DPool()->GetStats().activeBindings + remaining;
    }

    uint32_t Scene::RequiredCubeBindings() const
    {
        Set<FTexture const*> pending(GLOBAL_ALLOC);
        for (auto const& component : components)
            if (component.type == "ReflectionProbe" && component.reflection.capture &&
                !reflectionTextures.contains(component.reflection.capture))
                pending.insert(component.reflection.capture.get());
        return gpu->GetTextureCubePool()->GetStats().activeBindings + uint32_t(pending.size());
    }

    bool SceneData::Append(SceneData&& other, int parent)
    {
        auto insert = order.end();
        if (parent >= 0)
        {
            insert = std::find(order.begin(), order.end(), parent);
            if (insert == order.end())
                return false;
            ++insert;
        }
        if (nodes.empty() && parent < 0)
        {
            probes = std::move(other.probes);
            probeIssue = std::move(other.probeIssue);
            lightmap = std::move(other.lightmap);
            lightmapIssue = std::move(other.lightmapIssue);
        }
        for (auto& region : other.probeRegions)
        {
            if (region.node >= 0)
                region.node += int(nodes.size());
            probeRegions.push_back(std::move(region));
        }
        const int nodeBase = int(nodes.size()), skinBase = int(skins.size()), clipBase = int(clips.size());
        const int materialBase = int(materials.size());
        const uint32_t meshBase = uint32_t(meshes.size());
        const uint32_t textureBase = uint32_t(textures.size());
        for (auto& n : other.nodes)
        {
            if (n.parent >= 0)
                n.parent += nodeBase;
            else if (parent >= 0)
            {
                n.parent = parent;
                n.rest.position += nodes[parent].origin;
            }
        }
        for (auto& i : other.order)
            i += nodeBase;
        for (auto& s : other.skins)
        {
            if (s.root >= 0)
                s.root += nodeBase;
            if (s.animatorRoot >= 0)
                s.animatorRoot += nodeBase;
            for (auto& j : s.joints)
                j += nodeBase;
        }
        for (auto& m : other.meshes)
        {
            m.node += nodeBase;
            if (m.skin >= 0)
                m.skin += skinBase;
        }
        for (auto& instance : other.instances)
        {
            instance.node += nodeBase;
            instance.material += materialBase;
            instance.mesh += meshBase;
            instance.motionID = nextMotionID++;
        }
        for (auto& m : other.materials)
            RemapTextures(m, [&](uint32_t id) { return id + textureBase; });
        for (auto& c : other.cameras)
            c.node += nodeBase;
        for (auto& v : other.volumes)
            v.node += nodeBase;
        for (auto& l : other.lights)
            l.node += nodeBase;
        for (auto& c : other.clips)
            for (auto& ch : c.channels)
                ch.node += nodeBase;
        for (auto& t : other.tracks)
            for (auto& s : t.strips)
                s.clip += clipBase;
        auto append = [](auto& dst, auto& src)
        { dst.insert(dst.end(), std::make_move_iterator(src.begin()), std::make_move_iterator(src.end())); };
        append(nodes, other.nodes);
        order.insert(insert, other.order.begin(), other.order.end());
        append(meshes, other.meshes);
        append(instances, other.instances);
        append(volumes, other.volumes);
        append(materials, other.materials);
        append(materialNames, other.materialNames);
        append(materialIDs, other.materialIDs);
        append(components, other.components);
        append(textures, other.textures);
        append(skins, other.skins);
        append(clips, other.clips);
        ShareClipKeys();
        append(tracks, other.tracks);
        append(cameras, other.cameras);
        append(lights, other.lights);
        ResolveArmatures();
        return true;
    }
    const char* SceneData::ReparentError(int node, int parent, Transform* basis) const
    {
        // Deleted nodes retain their IDs for skinning, but are no longer in the hierarchy.
        if (std::find(order.begin(), order.end(), node) == order.end() || parent < -1 ||
            (parent >= 0 && std::find(order.begin(), order.end(), parent) == order.end()))
            return "Object is no longer in the hierarchy";
        auto const& n = nodes[node];
        if (n.parent == parent)
            return parent < 0 ? "Already at the scene root" : "Already a child of this object";
        for (int i = parent; i >= 0; i = nodes[i].parent)
            if (i == node)
                return "Cannot parent an object to itself or its descendants";

        auto space = n.parent >= 0 ? nodes[n.parent].world : mat4(1);
        if (parent >= 0)
        {
            auto const& world = nodes[parent].world;
            if (determinant(mat3(world)) == 0)
                return "Cannot parent to a singular transform";
            space = inverse(world) * space;
        }
        // Factor the change of parent space without dividing by the object's own (possibly zero) scale.
        auto axes = mat3(space) * mat3_cast(n.pose.rotation);
        float3 scale{length(axes[0]), length(axes[1]), length(axes[2])};
        for (int i = 0; i < 3; ++i)
        {
            if (!(scale[i] > 0) || !std::isfinite(scale[i]))
                return "Cannot preserve a singular parent transform";
            axes[i] /= scale[i];
        }
        if (std::abs(dot(axes[0], axes[1])) > 1e-4f || std::abs(dot(axes[1], axes[2])) > 1e-4f ||
            std::abs(dot(axes[2], axes[0])) > 1e-4f)
            return "Cannot preserve the world transform: the new local transform would require shear";
        if (basis)
        {
            if (determinant(axes) < 0)
            {
                axes[0] = -axes[0];
                scale.x = -scale.x;
            }
            *basis = {.position = float3(space * float4(n.pose.position, 1)),
                      .rotation = normalize(quat_cast(axes)), .scale = scale};
        }
        return nullptr;
    }
    bool SceneData::Reparent(int node, int parent)
    {
        Transform basis;
        if (ReparentError(node, parent, &basis))
            return false;

        // Move the contiguous preorder subtree, leaving node IDs and references untouched.
        auto first = std::find(order.begin(), order.end(), node), last = first + 1;
        int ancestor = node;
        for (; last != order.end(); ++last)
        {
            int nextParent = nodes[*last].parent;
            while (ancestor != node && ancestor != nextParent)
                ancestor = nodes[ancestor].parent;
            if (ancestor != nextParent)
                break;
            ancestor = *last;
        }
        auto dest = parent < 0 ? order.end() : std::find(order.begin(), order.end(), parent) + 1;
        if (dest < first)
            std::rotate(dest, first, last);
        else if (dest > last)
            std::rotate(first, last, dest);

        auto& n = nodes[node];
        n.AlignPose(basis);
        n.rest.scale *= basis.scale;
        n.animationScaleFactor *= basis.scale;
        n.parent = parent;
        ResolveArmatures();
        return true;
    }
    Vector<int> SceneData::DeleteSubtrees(Span<const int> roots, Vector<GeometryHandle>& geometry,
                                          Vector<TextureHandle>& density)
    {
        Vector<uint8_t> removed(nodes.size(), 0, GLOBAL_ALLOC);
        for (int root : roots)
            removed[root] = 1;
        for (int i : order)
            if (nodes[i].parent >= 0)
                removed[i] |= removed[nodes[i].parent];

        // Keep node IDs stable. Surviving skins can still use a removed joint's last world transform.
        std::erase_if(order, [&](int i) { return removed[i]; });
        if (std::erase_if(probeRegions, [&](auto& region) { return region.node >= 0 && removed[region.node]; }) &&
            probeRegions.empty())
            probes.field.reset();
        auto removedNode = [&](auto const& item) { return removed[item.node]; };
        if (!components.empty())
        {
            HashSet<uint64_t> removedOwners(GLOBAL_ALLOC);
            for (size_t i = 0; i < removed.size(); ++i)
                if (removed[i])
                    removedOwners.insert(nodes[i].documentID);
            std::erase_if(components, [&](auto const& c) { return removedOwners.contains(c.owner); });
        }
        if (std::erase_if(instances, removedNode))
        {
            // A mesh can outlive the first node that referenced it.
            Vector<uint32_t> remap(meshes.size(), UINT32_MAX, GLOBAL_ALLOC);
            Vector<Mesh> retained(GLOBAL_ALLOC);
            retained.reserve(std::min(meshes.size(), instances.size()));
            for (auto& instance : instances)
            {
                auto& index = remap[instance.mesh];
                if (index == UINT32_MAX)
                {
                    index = uint32_t(retained.size());
                    auto& mesh = retained.emplace_back(std::move(meshes[instance.mesh]));
                    mesh.node = instance.node;
                }
                instance.mesh = index;
            }
            for (size_t i = 0; i < meshes.size(); ++i)
                if (remap[i] == UINT32_MAX)
                    geometry.push_back(meshes[i].geometry);
            meshes = std::move(retained);
        }
        for (auto const& v : volumes)
            if (removed[v.node])
                density.push_back(v.texture);
        std::erase_if(volumes, removedNode);
        std::erase_if(lights, removedNode);
        for (auto& clip : clips)
        {
            auto lost = std::erase_if(clip.channels, removedNode);
            if (clip.targetRoot &&
                (lost || std::ranges::any_of(roots, [&](int i) { return nodes[i].documentID == clip.targetRoot; })))
            {
                clip.channels.clear();
                clip.issue = "The animated hierarchy was deleted. Relink in Assets.";
            }
        }

        Vector<int> cameraMap(GLOBAL_ALLOC);
        int next = 0;
        for (auto const& camera : cameras)
            cameraMap.push_back(removedNode(camera) ? -1 : next++);
        std::erase_if(cameras, removedNode);
        ResolveArmatures();
        return cameraMap;
    }
    static FSerializedBounds TransformBounds(FSerializedBounds const& box, mat4 const& transform)
    {
        float3 center = transform * float4((box.min + box.max) * .5f, 1);
        float3 half = (box.max - box.min) * .5f;
        float3 extent = abs(float3(transform[0])) * half.x + abs(float3(transform[1])) * half.y +
            abs(float3(transform[2])) * half.z;
        return {center - extent, center + extent};
    }
    FSerializedBounds SceneVolume::Bounds(mat4 const& world) const
    {
        return TransformBounds({medium.boundsMin, medium.boundsMax}, world);
    }
    FSerializedBounds Mesh::Bounds(mat4 const& transform) const
    {
        if (source->curve)
            return TransformBounds(source->curve->bounds, transform);
        auto bounds = FSerializedBounds::Empty();
        for (size_t i = 0; i < source->vertices.size(); ++i)
        {
            auto pos = source->vertices[i].position;
            if (Deformable() && i < packed.size())
                pos = packed[i].position;
            bounds += float3(transform * float4(pos, 1));
        }
        return bounds;
    }
    // Run on the incoming scene after its initial pose and skin buffers are ready.
    int SceneData::PlaceAt(float3 point)
    {
        if (order.empty())
            return -1;
        auto bounds = FSerializedBounds::Empty();
        Vector<FSerializedBounds> local(meshes.size(), FSerializedBounds::Empty(), GLOBAL_ALLOC);
        for (auto const& instance : instances)
        {
            auto const& node = nodes[instance.node];
            if (!node.visible)
                continue;
            auto& box = local[instance.mesh];
            if (!box.IsValid())
                box = meshes[instance.mesh].Bounds(mat4(1));
            if (box.IsValid())
                bounds += TransformBounds(box, node.world);
        }
        int root = order.front();
        float3 anchor = float3(nodes[root].OriginWorld()[3]);
        if (bounds.IsValid())
        {
            anchor = (bounds.min + bounds.max) * .5f;
            anchor.y = bounds.min.y;
        }
        if (std::ranges::count_if(order, [&](int i) { return nodes[i].parent < 0; }) > 1)
        {
            // Keep authored transforms and animation tracks local to one selectable placement.
            root = int(nodes.size());
            for (int i : order)
                if (nodes[i].parent < 0)
                    nodes[i].parent = root;
            nodes.push_back({.name = name, .origin = anchor});
            order.insert(order.begin(), root);
        }
        auto& node = nodes[root];
        const float3 shift = point - anchor;
        node.rest.position += shift;
        node.pose.position += shift;
        node.animationTranslationOffset += shift;
        PropagateTransforms();
        return root;
    }
    float3 SceneData::GeometryCenter(int node) const
    {
        auto bounds = FSerializedBounds::Empty();
        for (auto const& instance : instances)
            if (instance.node == node)
                bounds += meshes[instance.mesh].Bounds(mat4(1));
        for (auto const& volume : volumes)
            if (volume.node == node)
                bounds += volume.Bounds(mat4(1));
        return (bounds.min + bounds.max) * .5f;
    }
    static float4 Sample(Channel const& c, float time, size_t block = 0, size_t stride = 1)
    {
        auto const& keys = *c.keys;
        auto b = std::upper_bound(keys.times.begin(), keys.times.end(), time);
        size_t a = b == keys.times.begin() ? 0 : size_t(b - keys.times.begin() - 1);
        bool cubic = c.interpolation == Interpolation::Cubic;
        auto value = [&](size_t i) { return keys.values[i * stride + block]; };
        float4 left = value(cubic ? 3 * a + 1 : a);
        if (time <= keys.times.front() || a + 1 == keys.times.size() || c.interpolation == Interpolation::Step)
            return left;
        float dt = keys.times[a + 1] - keys.times[a], u = (time - keys.times[a]) / dt;
        float4 right = value(cubic ? 3 * (a + 1) + 1 : a + 1);
        if (cubic)
        {
            float u2 = u * u, u3 = u2 * u;
            return left * (2 * u3 - 3 * u2 + 1) + value(3 * a + 2) * (dt * (u3 - 2 * u2 + u)) +
                right * (-2 * u3 + 3 * u2) + value(3 * (a + 1)) * (dt * (u3 - u2));
        }
        if (c.path == ChannelPath::Rotation)
        {
            auto q = slerp(quat(left.x, left.y, left.z, left.w), quat(right.x, right.y, right.z, right.w), u);
            return {q.x, q.y, q.z, q.w};
        }
        return mix(left, right, u);
    }
    void SceneData::Schedule(float seconds, int soloClip, Vector<ClipSample>& samples) const
    {
        samples.clear();
        if (soloClip >= 0)
        {
            samples.push_back({soloClip, seconds, 1});
            return;
        }
        for (auto const& track : tracks)
        {
            if (track.mute)
                continue;
            for (auto const& s : track.strips)
            {
                if (seconds < s.start || seconds > s.end || s.influence <= 0)
                    continue;
                float span = s.clipEnd - s.clipStart, elapsed = (seconds - s.start) * s.rate;
                if (span > 0)
                    samples.push_back({s.clip,
                                       s.clipStart + (s.cyclic ? std::fmod(elapsed, span) : std::min(elapsed, span)),
                                       s.influence});
            }
        }
    }

    void SceneData::SamplePose(Span<const ClipSample> samples, Span<const ClipSample> gameplay)
    {
        for (auto& light : lights)
            light.sampledPower = -1.f;
        for (int i : order)
        {
            nodes[i].pose = nodes[i].rest;
            for (auto& key : nodes[i].shapeKeys)
                key.pose = key.weight;
        }
        for (auto& pose : animatorPose)
        {
            pose.local = nodes[pose.node].rest;
            pose.weights = float3(0);
            pose.shapeInfluence = 0;
        }
        auto apply = [&](const ClipSample& sample, bool blend)
        {
            if (!clips[sample.clip].issue.empty() || sample.influence <= 0)
                return;
            auto& clip = clips[sample.clip];
            for (auto const& c : clip.channels)
            {
                auto& node = nodes[c.node];
                // A strip may address several rigs plus ordinary scene nodes in the same take.
                int slot = poseSlots.empty() ? -1 : poseSlots[c.node];
                if (slot == missingAnimator || (blend && slot < 0))
                    continue;
                auto& p = slot < 0 ? node.pose : animatorPose[slot].local;
                float influence = sample.influence;
                if (!sample.mask.empty())
                    influence *= sample.mask[&c - clip.channels.data()];
                if (influence <= 0)
                    continue;
                if (c.path == ChannelPath::Weights)
                {
                    if (blend)
                    {
                        auto& total = animatorPose[slot].shapeInfluence;
                        total += influence;
                        influence /= total;
                    }
                    auto& keys = node.shapeKeys;
                    size_t blocks = (keys.size() + 3) / 4;
                    for (size_t b = 0; b < blocks; ++b)
                    {
                        auto v = Sample(c, sample.time, b, blocks);
                        bool first = sample.mode == ClipSample::Mode::FromFirst;
                        auto ref = first ? Sample(c, clip.start, b, blocks) : float4(0);
                        for (size_t j = 0; j < 4 && b * 4 + j < keys.size(); ++j)
                        {
                            auto& key = keys[b * 4 + j];
                            if (first || sample.mode == ClipSample::Mode::Additive)
                                key.pose += (v[j] - (first ? ref[j] : key.weight)) * influence;
                            else
                                key.pose = mix(key.pose, v[j], influence);
                        }
                    }
                    continue;
                }
                if (blend)
                {
                    auto& total = animatorPose[slot].weights[int(c.path)];
                    total += influence;
                    influence /= total;
                }
                float4 v = Sample(c, sample.time);
                using Mode = ClipSample::Mode;
                if (sample.mode == Mode::Additive || sample.mode == Mode::FromFirst)
                {
                    // Local deltas keep the underlying motion and pivot offsets intact.
                    bool first = sample.mode == Mode::FromFirst;
                    float4 key = first ? Sample(c, clip.start) : float4(0);
                    switch (c.path)
                    {
                    case ChannelPath::Translation:
                        p.position += (first ? float3(v - key)
                                             : float3(v) + node.animationTranslationOffset - node.rest.position) *
                            influence;
                        break;
                    case ChannelPath::Scale:
                        p.scale += (first ? float3(v - key) * node.animationScaleFactor
                                          : float3(v) * node.animationScaleFactor - node.rest.scale) *
                            influence;
                        break;
                    case ChannelPath::Rotation:
                        {
                            auto q = normalize(quat(v.x, v.y, v.z, v.w));
                            auto delta = first ? inverse(normalize(quat(key.x, key.y, key.z, key.w))) * q
                                               : inverse(node.rest.rotation) * node.animationRotationOffset * q;
                            p.rotation = normalize(p.rotation * slerp(quat(0, 0, 0, 1), normalize(delta), influence));
                            break;
                        }
                    }
                    continue;
                }
                switch (c.path)
                {
                case ChannelPath::Translation:
                    p.position = mix(p.position, float3(v) + node.animationTranslationOffset, influence);
                    break;
                case ChannelPath::Scale:
                    p.scale = mix(p.scale, float3(v) * node.animationScaleFactor, influence);
                    break;
                case ChannelPath::Rotation:
                    p.rotation = normalize(slerp(
                        p.rotation, node.animationRotationOffset * normalize(quat(v.x, v.y, v.z, v.w)), influence));
                    break;
                }
            }
        };
        if (!gameplay.empty())
        {
            for (auto& sample : gameplay)
                if (sample.mode == ClipSample::Mode::Base)
                    apply(sample, true);
            // A clip missing a channel contributes its share of the rest pose to that channel.
            for (auto& pose : animatorPose)
            {
                auto& rest = nodes[pose.node].rest;
                if (pose.shapeInfluence > 0 && pose.shapeInfluence < 1)
                    for (auto& key : nodes[pose.node].shapeKeys)
                        key.pose = mix(key.weight, key.pose, pose.shapeInfluence);
                auto w = pose.weights;
                if (w.x > 0 && w.x < 1)
                    pose.local.position = mix(rest.position, pose.local.position, w.x);
                if (w.y > 0 && w.y < 1)
                    pose.local.rotation = normalize(slerp(rest.rotation, pose.local.rotation, w.y));
                if (w.z > 0 && w.z < 1)
                    pose.local.scale = mix(rest.scale, pose.local.scale, w.z);
            }
        }
        // A mask only attenuates keyed channels in its own layer.
        for (auto& sample : gameplay)
            if (sample.mode != ClipSample::Mode::Base)
                apply(sample, false);
        // Ordered Timeline overrides apply only to keyed channels.
        for (auto& sample : samples)
            apply(sample, false);
        // Publish once for hierarchy propagation and all Armatures sharing these bones.
        for (auto& pose : animatorPose)
            nodes[pose.node].pose = pose.local;
    }

    void SceneData::PropagateTransforms()
    {
        for (int i : order)
        {
            auto& n = nodes[i];
            n.world = (n.parent < 0 ? mat4(1) : nodes[n.parent].world) * n.pose.Matrix();
        }
    }

    void SceneData::Evaluate(float seconds, int soloClip)
    {
        Vector<ClipSample> samples(GLOBAL_ALLOC);
        Schedule(seconds, soloClip, samples);
        SamplePose(samples);
        PropagateTransforms();
    }

    ScriptComponent const* SceneData::Player(uint64_t id) const
    {
        auto it = std::ranges::find(components, id, &ScriptComponent::documentID);
        return it != components.end() && it->type == "Timeline" ? &*it : nullptr;
    }

    int SceneData::BoundClip(ScriptComponent const& player, int source) const
    {
        auto const& clip = clips[source];
        auto const& p = player.timeline;
        for (auto& slot : p.slots)
            if (slot.source == clip.documentID)
            {
                auto it = std::ranges::find(clips, slot.target, &Clip::documentID);
                return it == clips.end() || !slot.target ? -1 : int(it - clips.begin());
            }
        if (!p.bindOwner)
            return source;
        auto owner = std::ranges::find(nodes, player.owner, &Node::documentID);
        if (owner == nodes.end())
            return -1;
        auto root = owner->instanceRoot ? owner->instanceRoot : player.owner;
        return ClipForRoot(root, source);
    }

    const char* SceneData::MixerError(uint64_t owner, const AnimatorSettings& mixer) const
    {
        auto playable = [&](uint64_t id)
        {
            if (!id || id >= UINT64_MAX - 1)
                return false;
            if (!owner)
                return true;
            auto clip = std::ranges::find(clips, id, &Clip::documentID);
            return clip != clips.end() && AnimatorClip(owner, int(clip - clips.begin())) >= 0;
        };
        auto unit = [](float w) { return w >= 0 && w <= 1; };
        auto named = [](const String& s) { return !s.empty() && s.size() <= 128 && s.find('\0') == String::npos; };
        if (mixer.tree.size() > 63 || mixer.layers.size() > 32)
            return "An Animator supports up to 32 leaves and 32 layers.";
        int pending = mixer.tree.empty() ? 0 : 1;
        HashSet<StringView> names(GLOBAL_ALLOC);
        for (auto& node : mixer.tree)
        {
            if (!pending || !unit(node.value))
                return "Invalid blend tree or parameter value.";
            if (node.parameter.empty())
            {
                --pending;
                if (!playable(node.clip))
                    return "Choose a playable clip on this rig for every leaf.";
            }
            else
            {
                ++pending;
                if (node.clip || !named(node.parameter) || !names.insert(node.parameter).second)
                    return "Blend parameters need unique names and two children.";
            }
        }
        if (pending)
            return "A blend branch needs two children.";
        names.clear();
        for (auto& layer : mixer.layers)
        {
            if (!named(layer.name) || !names.insert(layer.name).second)
                return "Give every layer a unique name.";
            if (!unit(layer.weight) || !playable(layer.clip))
                return "Choose a playable layer clip and a weight between zero and one.";
            HashSet<uint64_t> bones(GLOBAL_ALLOC);
            for (auto& entry : layer.mask)
            {
                if (!entry.bone || entry.bone >= UINT64_MAX - 1 || !unit(entry.weight) ||
                    !bones.insert(entry.bone).second)
                    return "Each mask entry needs a distinct joint and a weight between zero and one.";
                if (owner)
                {
                    auto joint = std::ranges::find(nodes, entry.bone, &Node::documentID);
                    int root = AnimatorFor(int(joint - nodes.begin()));
                    if (root < 0 || nodes[root].documentID != owner || !joint->joint)
                        return "Choose an existing joint on this Animator's rig.";
                }
            }
        }
        names.clear();
        if (mixer.constraints.size() > 64)
            return "An Animator supports up to 64 IK constraints.";
        for (auto& k : mixer.constraints)
        {
            if (!named(k.name) || !names.insert(k.name).second || !unit(k.weight) || k.axis < 0 || k.axis > 6 ||
                !k.joint || !k.target || k.joint >= UINT64_MAX - 1 || k.target >= UINT64_MAX - 1 ||
                k.pole >= UINT64_MAX - 1)
                return "Choose a distinct IK name, a joint, a target and a weight between zero and one.";
            if (owner)
                if (auto issue = BindIK(owner, k, nullptr))
                    return issue;
        }
        return nullptr;
    }

    void SceneData::CompileMask(int clip, Span<const BoneWeight> mask, Vector<float>& weights) const
    {
        weights.clear();
        if (mask.empty())
            return;
        // A more specific bone overrides its ancestor. No matching rule means no contribution.
        for (auto& ch : clips[clip].channels)
        {
            float w = 0;
            for (int n = ch.node; n >= 0; n = nodes[n].parent)
            {
                auto entry = std::ranges::find(mask, nodes[n].documentID, &BoneWeight::bone);
                if (entry != mask.end() && (entry->children || n == ch.node))
                {
                    w = entry->weight;
                    break;
                }
            }
            weights.push_back(w);
        }
    }

    int SceneData::AnimatorClip(uint64_t owner, int source) const
    {
        if (size_t(source) >= clips.size())
            return -1;
        auto& clip = clips[source];
        auto playable = [&](int index)
        {
            auto& c = clips[index];
            return c.issue.empty() && !c.channels.empty() && std::isfinite(c.start) && std::isfinite(c.end) &&
                c.end > c.start;
        };
        if (clip.targetRoot)
        {
            int bound = ClipForRoot(owner, source);
            if (bound < 0)
            {
                auto node = std::ranges::find(nodes, owner, &Node::documentID);
                if (node != nodes.end() && node->instanceRoot && node->instanceRoot != owner)
                    bound = ClipForRoot(node->instanceRoot, source);
            }
            if (bound >= 0)
                source = bound;
        }
        // A placement may also contain cameras or another rig. Only accept this Animator's channels.
        if (!playable(source))
            return -1;
        for (auto& channel : clips[source].channels)
        {
            int root = AnimatorFor(channel.node);
            if (root >= 0 && nodes[root].documentID == owner)
                continue;
            // A script can attach an Animator and set its clip in the same transaction.
            int n = channel.node;
            while (n >= 0 && nodes[n].documentID != owner && n != root)
                n = nodes[n].parent;
            if (n < 0 || nodes[n].documentID != owner)
                return -1;
        }
        return source;
    }

    int SceneData::ClipForRoot(uint64_t root, int source) const
    {
        auto& clip = clips[source];
        if (clip.targetRoot == root)
            return source;
        if (clip.part.empty())
            return -1;
        for (size_t i = 0; i < clips.size(); ++i)
            if (clips[i].assetID == clip.assetID && clips[i].part == clip.part && clips[i].targetRoot == root)
                return int(i);
        return -1;
    }

    bool SceneData::BakeTimelineSlots(String& error)
    {
        for (auto& player : components)
        {
            if (player.type != "Timeline")
                continue;
            auto& p = player.timeline;
            Vector<TimelineSlot> slots(GLOBAL_ALLOC);
            for (auto const& track : tracks)
            {
                if (track.sequence != p.sequence)
                    continue;
                for (auto& strip : track.strips)
                {
                    if (size_t(strip.clip) >= clips.size())
                    {
                        error = "Invalid Timeline strip";
                        return false;
                    }
                    auto id = clips[strip.clip].documentID;
                    if (std::ranges::find(slots, id, &TimelineSlot::source) != slots.end())
                        continue;
                    int index = BoundClip(player, strip.clip);
                    if (index < 0 || !clips[index].issue.empty())
                    {
                        error = Format("Timeline #{} has an unresolved slot for '{}'.", player.documentID,
                                       clips[strip.clip].name);
                        return false;
                    }
                    slots.push_back({id, clips[index].documentID});
                }
            }
            p.slots = std::move(slots);
            p.bindOwner = false;
        }
        return true;
    }

    void SceneData::MakeUnique(ScriptComponent& player, uint64_t sequence)
    {
        auto& p = player.timeline;
        const size_t count = tracks.size();
        for (size_t i = 0; i < count; ++i)
            if (tracks[i].sequence == p.sequence)
            {
                auto copy = tracks[i];
                copy.documentID = 0;
                copy.sequence = sequence;
                std::erase_if(copy.data.bindings, [&](auto& b) { return b.player != player.documentID; });
                for (auto& strip : copy.strips)
                    strip.documentID = 0;
                tracks.push_back(std::move(copy));
            }
        p.sequence = sequence;
    }

    bool SceneData::AuditionOnOpen() const
    {
        // Preserve the first-take preview of legacy embedded animation. A binding alone is inert.
        return tracks.empty() && !clips.empty() && !clips.front().targetRoot &&
            std::ranges::none_of(components,
                                 [](auto const& c) { return c.type == "Timeline" || c.type == "Animator"; });
    }

    float SceneData::Duration(uint64_t sequence) const
    {
        float end = 0;
        for (auto const& tr : tracks)
            if (!sequence || tr.sequence == sequence)
                end = std::max(end, tr.Duration());
        return end;
    }
    static void Morph(Asset::Mesh const& mesh, Vector<float> const& weights, Vector<FVertex>& out)
    {
        out.clear();
        bool rebuild = false;
        for (size_t t = 0; t < weights.size(); ++t)
        {
            float w = weights[t];
            if (w == 0)
                continue;
            if (out.empty())
                out.assign(mesh.vertices.begin(), mesh.vertices.end());
            auto const& target = mesh.targets[t];
            rebuild |= !target.positions.empty() && target.normals.empty();
            auto add = [&](auto const& deltas, auto field)
            {
                for (size_t i = 0; i < deltas.size(); ++i)
                    out[i].*field += w * deltas[i];
            };
            add(target.positions, &FVertex::position);
            add(target.normals, &FVertex::normal);
            add(target.tangents, &FVertex::tangent);
        }
        if (rebuild)
            RecomputeNormals(out, mesh.indices);
        for (size_t i = 0; i < out.size(); ++i)
        {
            auto& v = out[i];
            v.normal = dot(v.normal, v.normal) > 1e-12f ? normalize(v.normal) : mesh.vertices[i].normal;
            v.tangent -= v.normal * dot(v.normal, v.tangent);
            if (dot(v.tangent, v.tangent) < 1e-12f)
                v.tangent = cross(v.normal, std::abs(v.normal.y) < .9f ? float3(0, 1, 0) : float3(1, 0, 0));
            v.tangent = normalize(v.tangent);
        }
    }

    bool Mesh::PackDeformed(Vector<Skin> const& skins, Vector<Node> const& nodes)
    {
        auto* binding = skin >= 0 ? &skins[skin] : nullptr;
        // Cache the pre-skin surface independently of the skeleton's motion.
        bool changed = cachedWeights.size() != source->targets.size();
        cachedWeights.resize(source->targets.size());
        for (size_t t = 0; t < cachedWeights.size(); ++t)
        {
            float weight = nodes[node].shapeKeys[t].Value();
            changed |= cachedWeights[t] != weight;
            cachedWeights[t] = weight;
        }
        if (changed)
            Morph(*source, cachedWeights, morphed);
        changed |= packed.size() != source->vertices.size();
        if (detached || !binding)
        {
            changed |= !palette.empty();
            palette.clear();
        }
        else
        {
            changed |= palette.size() != binding->joints.size();
            palette.resize(binding->joints.size());
            mat4 invMesh = inverse(nodes[node].world);
            for (size_t i = 0; i < palette.size(); ++i)
            {
                int joint = boundJoints.empty() ? binding->joints[i] : boundJoints[i];
                mat4 matrix = invMesh * nodes[joint].world * binding->inverseBind[i];
                changed = changed || matrix != palette[i];
                palette[i] = matrix;
            }
        }
        if (!changed)
            return false;
        packed.resize(source->vertices.size());
        for (size_t i = 0; i < packed.size(); ++i)
        {
            auto v = morphed.empty() ? source->vertices[i] : morphed[i];
            if (!palette.empty())
            {
                auto j = source->joints[i];
                auto w = source->weights[i];
                mat4 d = palette[j.x] * w.x + palette[j.y] * w.y + palette[j.z] * w.z + palette[j.w] * w.w;
                v.position = float3(d * float4(v.position, 1));
                mat3 linear(d);
                if (std::abs(determinant(linear)) > 1e-8f)
                {
                    v.normal = normalize(transpose(inverse(linear)) * v.normal);
                    v.tangent = normalize(linear * v.tangent);
                }
            }
            packed[i] = FDynamicVertex::Pack(v);
        }
        return true;
    }

    int SceneData::ProbeIndex(int node) const
    {
        if (node >= 0)
            for (size_t i = 0; i < probeRegions.size(); ++i)
                if (probeRegions[i].node == node)
                    return int(i);
        return -1;
    }

    void SceneData::CreateProbeOwner(ProbeRegion& region)
    {
        // Preserve the exact world bounds of existing bakes. The node pivot is
        // the box center, so scaling and the standard transform handles use it.
        region.node = int(nodes.size());
        const float3 center = region.grid.axes * (.5f * (region.grid.lower + region.grid.upper));
        nodes.push_back({.name = region.name, .origin = center});
        order.push_back(region.node);
    }

    String const& SceneData::ProbeName(ProbeRegion const& region) const
    {
        return region.node < 0 ? region.name : nodes[region.node].name;
    }

    bool SceneData::ProbeVisible(ProbeRegion const& region) const
    {
        return region.node < 0 || nodes[region.node].visible;
    }

    // Preview playback must not move the bake or change its cook key.
    mat4 SceneData::RestWorld(int node) const
    {
        mat4 world(1);
        for (int i = node; i >= 0; i = nodes[i].parent)
            world = nodes[i].rest.Matrix() * world;
        return world;
    }

    static float3 AxisLengths(mat3 const& basis)
    {
        return {length(basis[0]), length(basis[1]), length(basis[2])};
    }

    static FProbeGrid TransformGrid(FProbeGrid grid, mat4 const& transform)
    {
        if (transform == mat4(1))
            return grid;
        const mat3 basis = mat3(transform) * grid.axes;
        const float3 scale = AxisLengths(basis);
        for (int i = 0; i < 3; ++i)
            grid.axes[i] = scale[i] > 0 ? basis[i] / scale[i] : float3(0);
        if (grid.ValidAxes())
        {
            const float3 offset = inverse(grid.axes) * float3(transform[3]);
            grid.lower = grid.lower * scale + offset;
            grid.upper = grid.upper * scale + offset;
        }
        return grid;
    }

    FProbeGrid SceneData::ProbeWorldGrid(ProbeRegion const& region) const
    {
        auto grid = TransformGrid(region.grid, RestWorld(region.node));
        grid.SetSpacing(probes.spacing);
        return grid;
    }

    bool SceneData::SetProbeWorldGrid(ProbeRegion& region, FProbeGrid grid) const
    {
        const mat4 world = RestWorld(region.node);
        const auto current = TransformGrid(region.grid, world);
        if (!current.ValidAxes() || !grid.ValidAxes())
            return false;
        if (grid.axes == current.axes)
        {
            // Resizing keeps the authored basis exactly, including through repeated face drags.
            const float3 offset = inverse(grid.axes) * float3(world[3]);
            const float3 scale = AxisLengths(mat3(world) * region.grid.axes);
            grid.lower = (grid.lower - offset) / scale;
            grid.upper = (grid.upper - offset) / scale;
            grid.axes = region.grid.axes;
        }
        else
        {
            grid = TransformGrid(grid, inverse(world));
            if (!grid.ValidAxes())
                return false;
        }
        grid.counts = uint3(4); // Only the scene lattice owns a resolution.
        region.grid = grid;
        return true;
    }

    SceneProbeLayout SceneData::ProbeLayout(ProbeRegion const* draft) const
    {
        SceneProbeLayout layout;
        if (!std::isfinite(probes.spacing) || probes.spacing <= 0) return {};
        auto regions = Span<const ProbeRegion>(probeRegions);
        if (regions.empty() && draft) regions = {draft, 1};
        auto bounds = FSerializedBounds::Empty();
        Vector<uint64_t> hashes(GLOBAL_ALLOC);
        for (auto const& region : regions)
        {
            if (!ProbeVisible(region)) continue;
            auto box = ProbeWorldGrid(region);
            if (!box.ValidAxes() || !all(greaterThan(box.upper, box.lower)) ||
                region.minLevel < 0 || region.maxLevel > 2 || region.minLevel > region.maxLevel)
                return {};
            for (auto p : box.Corners())
            {
                if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return {};
                bounds += p;
            }
            layout.regions.push_back({box, region.minLevel, region.maxLevel});
            layout.levels = std::max(layout.levels, region.maxLevel);
            hashes.push_back(FNV1a64CombineBytes(FNV1a64(region.minLevel, region.maxLevel), &box, sizeof(box)));
        }
        if (layout.regions.empty()) return {};
        // Anchor every level at world zero. Extending the union by whole cells
        // preserves the original probe locations, even for negative coordinates.
        float3 first = floor(bounds.min / probes.spacing);
        float3 end = ceil(bounds.max / probes.spacing);
        layout.grid.lower = first * probes.spacing;
        layout.grid.upper = end * probes.spacing;
        const float3 dims = end - first;
        if (!all(greaterThan(dims, float3(0))) || !all(lessThan(dims, float3(1 << 20)))) return {};
        layout.grid.counts = uint3(dims) + 1u;
        std::sort(hashes.begin(), hashes.end());
        layout.hash = FNV1a64CombineBytes(FNV1a64(probes.spacing), hashes.data(), hashes.size() * sizeof(uint64_t));
        return layout;
    }

    bool SceneData::ProbeGridMatches() const
    {
        if (!probes.field) return false;
        auto layout = ProbeLayout();
        auto& field = *probes.field;
        return layout.grid == field.grid && (!field.layoutHash || layout.hash == field.layoutHash);
    }

    bool ProbeBakePreset::Matches(SceneProbes const& s) const
    {
        return s.samples == gather && s.initialTrainingSamples == initialTraining &&
            s.targetCacheRSE == targetRSE && s.absoluteTrainingTolerance == absoluteTolerance &&
            s.requiredConvergence == requiredPercent &&
            (s.precomputeRadianceTransfer || s.adaptiveSampling == adaptiveStaticSampling) &&
            !s.adaptiveGather && s.bounces == 4 && s.lightSamplerMode == LightSampler::BVH &&
            s.surfaceCache && s.adaptiveTraining && s.stopAtCacheRSE && s.perProbeRSE && s.maxCellSamples == 0;
    }

    void ProbeBakePreset::Apply(SceneProbes& s) const
    {
        s.samples = gather;
        s.initialTrainingSamples = initialTraining;
        s.targetCacheRSE = targetRSE;
        s.absoluteTrainingTolerance = absoluteTolerance;
        s.requiredConvergence = requiredPercent;
        s.adaptiveSampling = adaptiveStaticSampling;
        s.adaptiveGather = false;
        s.bounces = 4;
        s.lightSamplerMode = LightSampler::BVH;
        s.surfaceCache = s.adaptiveTraining = s.stopAtCacheRSE = s.perProbeRSE = true;
        s.maxCellSamples = 0;
    }

    void SceneProbes::Adopt(FProbeVolume const& v)
    {
        spacing = v.grid.Step().x;
        samples = v.paths ? v.paths : 4096;
        adaptiveGather = false; // Standalone fields store only the gather ceiling.
        guide = ProbeBakeSettings::DefaultGuide;
        trainingSamples = 0; // Standalone probe assets omit the training budget.
        adaptiveTraining = stopAtCacheRSE = perProbeRSE = false;
        bounces = v.bounces;
        adaptiveSampling = (v.bakeOptions & FProbeVolume::AdaptiveSamples) != 0;
        surfaceCache = (v.bakeOptions & FProbeVolume::SurfaceCache) != 0;
        lightSamplerMode = (v.bakeOptions & FProbeVolume::LightBVH) ? LightSampler::BVH : LightSampler::Uniform;
        maxProbes = v.bakeOptions >> FProbeVolume::ProbeCapShift;
        visibility = !v.validity.empty();
        precomputeRadianceTransfer = !v.transfer.empty();
        sunHalfArc = degrees(v.sunHalfArc);
    }

    Vector<uint32_t> SceneData::ProbeContributors() const
    {
        Vector<uint32_t> mask(GLOBAL_ALLOC);
        Vector<uint8_t> animated(nodes.size(), GLOBAL_ALLOC);
        for (auto const& clip : clips)
            for (auto const& channel : clip.channels)
                if (uint32_t(channel.node) < animated.size())
                    animated[channel.node] = 1;
        for (auto const& instance : instances)
        {
            if (!nodes[instance.node].visible)
                continue;
            auto const& mesh = meshes[instance.mesh];
            bool fixed = instance.contributeGI && !mesh.Deformable() && !mesh.source->curve;
            for (int i = instance.node; i >= 0 && fixed; i = nodes[i].parent)
                fixed = !animated[i];
            mask.push_back(fixed);
        }
        return mask;
    }

    uint32_t SceneData::MainDirectional(bool hdriSun) const
    {
        if (mainLightSource == MainLightSource::HDRI)
            return hdriSun ? 1u : 0u;
        if (mainLightSource == MainLightSource::Auto && hdriSun)
            return 1;
        uint32_t ordinal = uint32_t(hdriSun);
        for (auto const& light : lights)
        {
            if ((light.light.flags & kGSLightTypeMask) != kGSLightTypeDirectional || !nodes[light.node].visible)
                continue;
            ++ordinal;
            if (mainLightSource == MainLightSource::Auto || (mainLightID && light.documentID == mainLightID))
                return ordinal;
        }
        return 0;
    }

    bool SceneData::IsProbeSun(SceneLight const& light) const
    {
        if (!light.contributeGI || (light.light.flags & kGSLightTypeMask) != kGSLightTypeDirectional)
            return false;
        return probeSunSource == ProbeSunSource::Auto ||
               (probeSunSource == ProbeSunSource::SceneNode && nodes[light.node].documentID == probeSunNodeID);
    }

    bool SceneData::ProbeUsesHDRISun() const
    {
        // APV Auto defers to authored directionals, including animated or hidden ones.
        return probeSunSource == ProbeSunSource::HDRI ||
               (probeSunSource == ProbeSunSource::Auto && std::ranges::none_of(lights, [](auto const& l)
                { return (l.light.flags & kGSLightTypeMask) == kGSLightTypeDirectional; }));
    }

    FEnvironmentSunSettings SceneData::SunSettings() const
    {
        if (environmentSunMode == EnvironmentSunMode::Off ||
            (mainLightSource != MainLightSource::HDRI && !ProbeUsesHDRISun()))
            return {};
        return {environmentSunMode, environmentSunMode == EnvironmentSunMode::Manual ? environmentSunThreshold : 10.f};
    }

    float3 Scene::EnvironmentSunDirection() const
    {
        auto d = environmentSun.direction;
        float a = radians(environmentAzimuth), c = std::cos(a), s = std::sin(a);
        return {c * d.x - s * d.z, d.y, s * d.x + c * d.z};
    }

    static void HashSun(SceneData const& scene, auto add)
    {
        auto sun = scene.SunSettings();
        if (sun.mode == EnvironmentSunMode::Off)
            return;
        add(1u); // Sun fit revision.
        add(sun.mode);
        if (sun.mode == EnvironmentSunMode::Manual)
        {
            add(sun.threshold);
            add(scene.environmentSunAngle);
        }
        add(scene.environmentUseShadow);
    }

    // Session-local key for in-flight jobs and LM previews. GPU table indices and
    // unused assets can change when a realtime-only object is inserted or deleted.
    uint64_t SceneData::BakeStamp(bool probes) const
    {
        auto h = kFNV1a64OffsetBasis;
        auto add = [&](auto const& v) { h = FNV1a64CombineBytes(h, &v, sizeof(v)); };
        if (probes)
        {
            add(probeSunSource);
            add(probeSunNodeID);
        }
        auto mask = probes ? ProbeContributors() : Vector<uint32_t>(GLOBAL_ALLOC);
        size_t cursor = 0;
        for (auto& instance : instances)
        {
            auto& node = nodes[instance.node];
            if (!node.visible || !(probes ? mask[cursor++] : instance.contributeGI))
                continue;
            add(instance.motionID);
            add(node.world);
            add(meshes[instance.mesh].source.get());
            auto material = materials[instance.material];
            RemapTextures(material, [&](uint32_t id)
            {
                add(textures[id].image.get());
                return 0u;
            });
            h = FNV1a64CombineBytes(h, &material, kMaterialBakeBytes);
        }
        add(emissiveNEE);
        add(environmentPower);
        add(useEnvironmentMap);
        if (useEnvironmentMap && environmentMap)
        {
            HashSun(*this, add);
            add(environmentMap.get());
            add(environmentTint);
            add(environmentAzimuth);
        }
        else
            add(environment);
        for (auto& l : lights)
            if (l.contributeGI && nodes[l.node].visible)
            {
                add(nodes[l.node].world);
                add(l.light);
                add(l.normalizePower);
                add(l.EffectivePower());
            }
        return h;
    }

    bool SceneData::MatchesProbeSource(FProbeVolume const& volume) const
    {
        return !volume.sourceHash || volume.sourceHash == ProbeSourceHash(volume);
    }

    // Hash authored contributors independently of upload order, GPU slots and camera state.
    uint64_t SceneData::ProbeSourceHash(FProbeVolume const& volume) const
    {
        uint64_t h =
            FNV1a64(FProbeVolume::FormatVersion, 2u /* topology-aware placement */, volume.paths, volume.bounces,
                    volume.bakeOptions, volume.transfer.empty(), volume.sun.empty());
        auto add = [&](auto const& v) { h = FNV1a64CombineBytes(h, &v, sizeof(v)); };
        auto texture = [&](FTexture const& t)
        {
            add(t.header);
            add(t.header10);
            add(t.bytes.ContentID());
        };
        auto pose = [&](int index)
        {
            for (size_t depth = 0; index >= 0 && depth < nodes.size(); depth++)
            {
                auto& n = nodes[index];
                add(n.rest.position);
                add(n.rest.rotation);
                add(n.rest.scale);
                add(n.origin);
                index = n.parent;
            }
        };
        add(volume.grid);
        add(volume.layoutHash);
        add(volume.sunCenter);
        add(volume.sunTangent);
        add(volume.sunHalfArc);
        // A split disk outside the APV sun arc still contributes to the fixed term.
        bool split = useEnvironmentMap && environmentMap && SunSettings().mode != EnvironmentSunMode::Off;
        if (!volume.sun.empty() && (split || volume.AzimuthSun()))
        {
            add(split);
            add(environmentUseShadow);
        }
        if (volume.transfer.empty() || (split && (volume.sun.empty() || !ProbeUsesHDRISun())))
        {
            add(environmentPower);
            add(useEnvironmentMap);
            if (useEnvironmentMap && environmentMap)
            {
                HashSun(*this, add);
                add(environmentTint);
                add(environmentAzimuth);
                texture(*environmentMap);
            }
            else
                add(environment);
        }
        auto mask = ProbeContributors();
        size_t cursor = 0;
        // Assign local IDs on first reference, independently of objects outside the bake.
        HashMap<uint32_t, uint32_t> meshIDs(GLOBAL_ALLOC), materialIDs(GLOBAL_ALLOC), textureIDs(GLOBAL_ALLOC);
        auto index = [&](auto& ids, uint32_t id)
        {
            return ids.try_emplace(id, uint32_t(ids.size())).first->second;
        };
        add(emissiveNEE);
        HashSet<Asset::Mesh const*> hashed(GLOBAL_ALLOC);
        HashSet<uint32_t> images(GLOBAL_ALLOC);
        for (auto& instance : instances)
        {
            if (!nodes[instance.node].visible || !mask[cursor++])
                continue;
            auto& m = meshes[instance.mesh];
            pose(instance.node);
            add(index(meshIDs, instance.mesh));
            add(index(materialIDs, instance.material));
            if (hashed.insert(m.source.get()).second)
            {
                add(m.source->vertices.ContentID());
                add(m.source->indices.ContentID());
            }
            if (uint32_t(instance.material) < materials.size())
            {
                auto material = materials[instance.material];
                auto normalized = material;
                RemapTextures(normalized, [&](uint32_t id) { return index(textureIDs, id); });
                h = FNV1a64CombineBytes(h, &normalized, kMaterialBakeBytes);
                for (auto id : {material.baseColorTexture, material.metallicRoughnessTexture, material.emissiveTexture,
                                material.transmissionTexture})
                    if (id < textures.size() && textures[id].image && images.insert(id).second)
                        texture(*textures[id].image);
            }
        }
        for (auto& l : lights)
        {
            if (!l.contributeGI || !nodes[l.node].visible)
                continue;
            if (!volume.sun.empty() && IsProbeSun(l))
            {
                add(kGSLightTypeDirectional);
                continue;
            }
            pose(l.node);
            add(l.light);
            add(l.normalizePower);
            add(l.intensityScale);
        }
        return h;
    }

    bool SceneLightmap::Valid() const
    {
        auto finiteRange = [](float v, float hi) { return std::isfinite(v) && v >= 0.f && v <= hi; };
        return size >= 1 && size <= FLightmap::MaxSize && (size & (size - 1)) == 0 && samples >= 1 &&
            samples <= (1u << 20) && bounces <= 16 && settings.trainingSamples >= 1 &&
            settings.trainingSamples <= (1u << 20) && settings.minSamples >= 1 && settings.minSamples <= (1u << 20) &&
            finiteRange(settings.cellSize, 10000.f) && finiteRange(settings.targetCacheRSE, 1.f) &&
            finiteRange(settings.targetGatherRSE, 1.f) && finiteRange(settings.absoluteError, 1.f) &&
            (!field || field->Valid());
    }

    void SceneLightmap::Adopt(FLightmap const& map)
    {
        size = map.size;
        samples = map.samples;
        bounces = map.bounces;
        settings.minSamples = std::min(settings.minSamples, samples);
    }

    uint64_t SceneData::LightmapSourceHash(FLightmap const& map) const
    {
        uint64_t h = FNV1a64(FLightmap::FormatVersion, map.size, map.bounces, map.indirectOnly, map.meshLocal);
        auto add = [&](auto const& v) { h = FNV1a64CombineBytes(h, &v, sizeof(v)); };
        auto texture = [&](FTexture const& t)
        {
            add(t.header);
            add(t.header10);
            add(t.bytes.ContentID());
        };
        auto pose = [&](int index)
        {
            for (size_t depth = 0; index >= 0 && depth < nodes.size(); depth++)
            {
                auto& n = nodes[index];
                add(n.rest.position);
                add(n.rest.rotation);
                add(n.rest.scale);
                add(n.origin);
                index = n.parent;
            }
        };
        add(emissiveNEE);
        add(environmentPower);
        add(useEnvironmentMap);
        if (useEnvironmentMap && environmentMap)
        {
            add(environmentTint);
            add(environmentAzimuth);
            HashSun(*this, add);
            texture(*environmentMap);
        }
        else
            add(environment);

        HashMap<uint32_t, uint32_t> meshIDs(GLOBAL_ALLOC), materialIDs(GLOBAL_ALLOC), textureIDs(GLOBAL_ALLOC);
        auto index = [&](auto& ids, uint32_t id) { return ids.try_emplace(id, uint32_t(ids.size())).first->second; };
        HashSet<Asset::Mesh const*> hashed(GLOBAL_ALLOC);
        HashSet<uint32_t> images(GLOBAL_ALLOC);
        for (auto& instance : instances)
        {
            if (!instance.contributeGI || !nodes[instance.node].visible)
                continue;
            auto& m = meshes[instance.mesh];
            if (m.Deformable() || !m.source || m.source->curve)
                continue;
            pose(instance.node);
            add(index(meshIDs, instance.mesh));
            add(index(materialIDs, instance.material));
            if (hashed.insert(m.source.get()).second)
            {
                add(m.source->vertices.ContentID());
                add(m.source->indices.ContentID());
                if (!map.meshLocal)
                    add(m.source->lightmapUV.ContentID());
            }
            if (uint32_t(instance.material) < materials.size())
            {
                auto material = materials[instance.material];
                auto normalized = material;
                RemapTextures(normalized, [&](uint32_t id) { return index(textureIDs, id); });
                h = FNV1a64CombineBytes(h, &normalized, kMaterialBakeBytes);
                for (auto id : {material.baseColorTexture, material.metallicRoughnessTexture, material.normalTexture,
                                material.emissiveTexture, material.transmissionTexture})
                    if (id < textures.size() && textures[id].image && images.insert(id).second)
                        texture(*textures[id].image);
            }
        }
        for (auto& l : lights)
        {
            if (!l.contributeGI || !nodes[l.node].visible)
                continue;
            pose(l.node);
            add(l.light);
            add(l.normalizePower);
            add(l.intensityScale);
        }
        return h;
    }

    bool SceneData::MatchesLightmapSource(FLightmap const& map, uint64_t sceneHash) const
    {
        // Bake and load already validated the immutable texels.
        if (!map.ValidLayout())
            return false;
        HashMap<Asset::Mesh const*, uint32_t> slots(GLOBAL_ALLOC);
        uint32_t receiver = 0;
        for (auto const& instance : instances)
        {
            if (!instance.contributeGI || uint32_t(instance.node) >= nodes.size() || !nodes[instance.node].visible)
                continue;
            if (uint32_t(instance.mesh) >= meshes.size())
                return false;
            auto const& m = meshes[instance.mesh];
            if (m.Deformable() || !m.source || m.source->curve || m.source->vertices.empty() || m.source->indices.empty())
                return false;
            if (!map.meshLocal && m.source->lightmapUV.size() != m.source->vertices.size())
                return false;
            uint32_t slot = slots.try_emplace(m.source.get(), uint32_t(slots.size())).first->second;
            if (receiver >= map.bindings.size())
                return false;
            auto const& b = map.bindings[receiver];
            if (b.instance != receiver || b.primitive != slot)
                return false;
            ++receiver;
        }
        if (receiver != map.bindings.size())
            return false;
        return !sceneHash || sceneHash == LightmapSourceHash(map);
    }

    void SceneData::DiscardStaleBakes()
    {
        if (probes.field && !ProbeGridMatches())
        {
            probes.field.reset();
            probeIssue = "Probe placement changed. Rebake to update lighting.";
        }
        else if (probes.field && !MatchesProbeSource(*probes.field))
        {
            probes.field.reset();
            probeIssue = "Cached probe field is stale. Rebake after scene changes.";
        }
        if (lightmap.field && !MatchesLightmapSource(*lightmap.field, lightmap.sceneHash))
        {
            lightmap.field.reset();
            lightmap.sceneHash = 0;
            lightmapIssue = "Cached lightmap is stale. Rebake after scene changes.";
        }
    }

    bool ReflectionProbeSettings::Valid() const
    {
        if (!std::isfinite(length(halfSize)) || any(lessThanEqual(halfSize, float3(0))) ||
            !std::isfinite(length(boxCenter)) || !std::isfinite(length(offset)) || !std::isfinite(length(bakedOrigin)) ||
            !std::isfinite(blend) || blend < 0 || normalization > 2 || width < 16 || width > 1024 ||
            (width & (width - 1)) || !samples ||
            samples > 4096 || !std::ranges::all_of(referenceSH, [](float x) { return std::isfinite(x); }))
            return false;
        return !capture ||
            (capture->IsValid() && capture->GetViewDimension() == RHITextureDimension::ECube &&
             (capture->GetFormat() == RHIResourceFormat::E5B9G9R9Ufloat ||
              capture->GetFormat() == RHIResourceFormat::R16G16B16A16SignedFloat) &&
             capture->GetWidth() == capture->GetHeight() && capture->GetNumLayers() == 6 &&
             capture->GetNumMips() > 1);
    }

    TextureHandle Scene::ReflectionTexture(ReflectionProbeSettings const& probe) const
    {
        auto it = reflectionTextures.find(probe.capture);
        return it == reflectionTextures.end() ? TextureHandle{} : it->second;
    }

    Vector<GSReflectionProbe> Scene::ReflectionRows()
    {
        Vector<GSReflectionProbe> rows(GLOBAL_ALLOC);
        gpu->GetTextureCubePool()->Reserve(RequiredCubeBindings());
        Set<FTexture const*> used(GLOBAL_ALLOC);
        for (auto const& component : components)
        {
            if (component.type != "ReflectionProbe" || !component.reflection.capture)
                continue;
            auto const& probe = component.reflection;
            used.insert(probe.capture.get());
            auto owner = std::ranges::find(nodes, component.owner, &Node::documentID);
            if (owner == nodes.end() || !owner->visible)
                continue;
            auto pivot = owner->OriginWorld();
            if (!probe.MatchesOrigin(pivot))
                continue;
            auto box = probe.BoxWorld(pivot);
            float det = determinant(mat3(box));
            if (det == 0 || !std::isfinite(det))
                continue;
            auto found = reflectionTextures.find(probe.capture);
            if (found == reflectionTextures.end())
            {
                TextureHandle texture;
                if (gpu->Upload(*probe.capture, texture, "Baked reflection probe") != GPUScene::Result::Ready)
                {
                    LOG(Editor, LogError, "Could not upload reflection capture for {}", owner->name);
                    continue;
                }
                found = reflectionTextures.emplace(probe.capture, texture).first;
            }
            auto dual = transpose(inverse(box));
            GSReflectionProbe row{};
            for (int i = 0; i < 3; ++i)
                row.worldToBox[i] = dual[i];
            row.captureOrigin = probe.bakedOrigin;
            row.blendDistance = probe.blend;
            row.texture = found->second.index;
            row.mipCount = probe.capture->GetNumMips();
            row.maximumGain = probe.normalization == 2 ? 4.f : float(probe.normalization);
            std::copy(probe.referenceSH.begin(), probe.referenceSH.end(), row.referenceSH);
            rows.push_back(row);
        }
        Vector<TextureHandle> retired(GLOBAL_ALLOC);
        std::erase_if(reflectionTextures,
                      [&](auto const& item)
                      {
                          if (used.contains(item.first.get()))
                              return false;
                          retired.push_back(item.second);
                          return true;
                      });
        if (!retired.empty())
            gpu->Retire(Vector<GeometryHandle>(GLOBAL_ALLOC), std::move(retired));
        auto inverseVolume = [](GSReflectionProbe const& r)
        {
            return std::abs(
                determinant(mat3(float3(r.worldToBox[0]), float3(r.worldToBox[1]), float3(r.worldToBox[2]))));
        };
        std::stable_sort(rows.begin(), rows.end(),
                         [&](auto const& a, auto const& b) { return inverseVolume(a) > inverseVolume(b); });
        return rows;
    }

    UniquePtr<GPUScene> Scene::CreateBakeScene(bool probes) const
    {
        auto mask = probes ? ProbeContributors() : Vector<uint32_t>(GLOBAL_ALLOC);
        if (!probes)
            for (auto& instance : instances)
                if (nodes[instance.node].visible)
                    mask.push_back(instance.contributeGI);
        if (mask.size() != gpu->GetInstanceCount() || std::ranges::none_of(mask, [](auto i) { return i != 0; }))
            return {};
        auto flags = emissiveNEE ? to_integer(kDefaultGPUSceneUpdateFlags) : 0u;
        return ConstructUnique<GPUScene>(GLOBAL_ALLOC, *gpu, Span<const uint32_t>(mask),
                                         Span<const GSLight>(bakeLights), flags);
    }

    void Scene::Commit()
    {
        gpu->BeginDynamicUpdate();
        for (auto& m : meshes)
        {
            if (!m.Deformable())
                continue;
            if (!m.PackDeformed(skins, nodes) && !m.initialUpload)
                continue;
            gpu->UpdateDynamicMeshCPU(m.geometry, m.packed,
                                      m.initialUpload ? Span<const uint32_t>(m.source->indices) : Span<const uint32_t>{});
            m.initialUpload = false;
        }
        gpu->EndDynamicUpdate();
        instanceNodes.clear();
        for (auto const& instance : instances)
            if (nodes[instance.node].visible)
                instanceNodes.push_back(instance.node);
        bool mapped = useEnvironmentMap && gpu->HasEnvironmentMap();
        bool split = mapped && environmentSun.diameter > 0;
        uint32_t lightCount = split ? 2 : 1;
        for (auto const& l : lights)
            lightCount += nodes[l.node].visible;
        auto visibleVolume = [&](SceneVolume const& v)
        {
            auto const& node = nodes[v.node];
            return node.visible && determinant(mat3(node.world)) != 0;
        };
        auto count = uint32_t(std::count_if(volumes.begin(), volumes.end(), visibleVolume));
        auto reflections = ReflectionRows();
        auto t = gpu->BeginScene(uint32_t(instanceNodes.size()), uint32_t(materials.size()), lightCount, true, count);
        t.mainDirectional = MainDirectional(split);
        t.probeField = probeHandle;
        t.reflectionProbes = reflections;
        volumeNodes.clear();
        for (auto const& volume : volumes)
        {
            if (!visibleVolume(volume))
                continue;
            auto& row = t.volumes[volumeNodes.size()];
            volumeNodes.push_back(volume.node);
            row = volume.medium;
            row.localToWorld = nodes[volume.node].world;
            row.densityTexture = volume.texture.index;
        }
        std::copy(materials.begin(), materials.end(), t.materials.begin());
        for (auto& m : t.materials)
            RemapTextures(m, [&](uint32_t id) { return textureHandles[id].index; });
        int idx = 0;
        for (auto const& instance : instances)
        {
            if (!nodes[instance.node].visible)
                continue;
            auto const& mesh = meshes[instance.mesh];
            auto tr = Transform::FromMatrix(nodes[instance.node].world);
            t.instances[idx] = GSInstance{.transform = tr.position,
                                          .rotation = tr.rotation,
                                          .scale = tr.scale,
                                          .materialIndex = uint32_t(instance.material),
                                          .resourceIndex = mesh.geometry.index};
            if (instance.contributeGI && !mesh.Deformable() && !mesh.source->curve)
                t.instances[idx].type |= to_integer(GSInstanceFlagsBits::LightmapReceiver);
            t.instanceMotionIDs[idx++] = instance.motionID;
        }
        t.lights[0] =
            GSLight{.flags = kGSLightTypeEnvironment | (mapped ? to_integer(GSLightFlagsBits::EnvironmentMap) : 0u) |
                             (environmentUseShadow ? to_integer(GSLightFlagsBits::UseShadow) : 0u),
                    .color = mapped ? environmentTint : environment,
                    .power = environmentPower,
                    .params = {environmentAzimuth, 0, 0, 0}};
        // Keep authored ordering until the two independent light tables are sorted.
        bakeLights.clear();
        bakeLights.push_back(t.lights[0]);
        size_t lightIndex = 1;
        if (split)
        {
            auto energy = environmentSun.irradiance * environmentTint;
            float power = max(energy.x, max(energy.y, energy.z));
            float diameter = publishedSunSettings.mode == EnvironmentSunMode::Manual && environmentSunAngle > 0
                ? radians(environmentSunAngle) : environmentSun.diameter;
            // Very narrow cones round to cos(theta) == 1 in the directional sampler.
            if (diameter < .001f)
                diameter = 0;
            GSLight sun{.flags = kGSLightTypeDirectional |
                                  (environmentUseShadow ? to_integer(GSLightFlagsBits::UseShadow) : 0u),
                        .color = power > 0 ? energy / power : float3(0),
                        .power = power * environmentPower,
                        .direction = EnvironmentSunDirection(),
                        .params = {diameter, 0, 0, 0}};
            bakeLights.push_back(sun);
            bakeLights.back().flags |= to_integer(GSLightFlagsBits::EnvironmentSun);
            if (!ProbeUsesHDRISun())
                bakeLights.back().flags |= to_integer(GSLightFlagsBits::FixedProbeLight);
            sun.flags |= to_integer(GSLightFlagsBits::BakedDiffuse);
            t.lights[lightIndex++] = sun;
        }
        for (size_t i = 0; i < lights.size(); i++)
        {
            if (!nodes[lights[i].node].visible)
                continue;
            auto l = lights[i].light;
            l.power = lights[i].EffectivePower();
            auto const& w = nodes[lights[i].node].world;
            l.position = float3(w[3]);
            l.direction = normalize(-float3(w[2]));
            auto type = l.flags & kGSLightTypeMask;
            if (type == kGSLightTypeRect || type == kGSLightTypeDisk)
            {
                auto u = float3(w[0]), v = -float3(w[1]);
                float width = std::max(length(u) * l.params.x, 1e-6f), height = std::max(length(v) * l.params.y, 1e-6f);
                bool disk = type == kGSLightTypeDisk;
                l.dpdu = normalize(u) * (disk ? 1.f : width);
                l.dpdv = normalize(v) * (disk ? 1.f : height);
                l.params = {width, height, 0, 0};
                if (lights[i].normalizePower)
                    l.power /= pi<float>() * (disk ? pi<float>() : 4.f) * width * height;
            }
            if (lights[i].contributeGI)
            {
                bakeLights.push_back(l);
                if (type == kGSLightTypeDirectional && !IsProbeSun(lights[i]))
                    bakeLights.back().flags |= to_integer(GSLightFlagsBits::FixedProbeLight);
                l.flags |= to_integer(GSLightFlagsBits::BakedDiffuse);
            }
            t.lights[lightIndex++] = l;
        }
        t.probeLights = bakeLights;
        gpu->EndScene(t, emissiveNEE ? to_integer(kDefaultGPUSceneUpdateFlags) : 0u);
        ++revision;
    }
} // namespace Editor
