#include "Scene.hpp"
#include <Math/Quantize.hpp>
#include <algorithm>
#include <cmath>
#include <unordered_set>
#include <glm/gtx/matrix_decompose.hpp>
#include <glm/gtx/quaternion.hpp>

namespace Editor
{
    Scene::Scene(RHIDevice* device, JobSystem* jobs) :
        gpu(ConstructUnique<GPUScene>(GLOBAL_ALLOC, device, jobs, GLOBAL_ALLOC, GPUSceneDesc{})),
        supportsMeshShaders(device->GetCapabilities().meshShaders)
    {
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
            for (auto& j : s.joints)
                j += nodeBase;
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
        append(tracks, other.tracks);
        append(cameras, other.cameras);
        append(lights, other.lights);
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
        return true;
    }
    Vector<int> SceneData::DeleteSubtree(int root, Vector<GeometryHandle>& geometry, Vector<TextureHandle>& density)
    {
        Vector<uint8_t> removed(nodes.size(), 0, GLOBAL_ALLOC);
        for (int i : order)
            removed[i] = i == root || (nodes[i].parent >= 0 && removed[nodes[i].parent]);

        // Keep node IDs stable. Surviving skins can still use a removed joint's last world transform.
        std::erase_if(order, [&](int i) { return removed[i]; });
        auto removedNode = [&](auto const& item) { return removed[item.node]; };
        if (!components.empty())
        {
            std::unordered_set<uint64_t> removedOwners;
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
            if (removed[v.node]) density.push_back(v.texture);
        std::erase_if(volumes, removedNode);
        std::erase_if(lights, removedNode);
        for (auto& clip : clips)
            std::erase_if(clip.channels, removedNode);

        Vector<int> cameraMap(GLOBAL_ALLOC);
        int next = 0;
        for (auto const& camera : cameras)
            cameraMap.push_back(removedNode(camera) ? -1 : next++);
        std::erase_if(cameras, removedNode);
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
            if (skin >= 0)
            {
                auto const& p = packed[i].position;
                pos = {dequantizeFP16(p[0]), dequantizeFP16(p[1]), dequantizeFP16(p[2])};
            }
            bounds += float3(transform * float4(pos, 1));
        }
        return bounds;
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
    static float4 Sample(Channel const& c, float time)
    {
        auto b = std::upper_bound(c.times.begin(), c.times.end(), time);
        size_t a = b == c.times.begin() ? 0 : size_t(b - c.times.begin() - 1);
        bool cubic = c.interpolation == Interpolation::Cubic;
        float4 left = c.values[cubic ? 3 * a + 1 : a];
        if (time <= c.times.front() || a + 1 == c.times.size() || c.interpolation == Interpolation::Step)
            return left;
        float dt = c.times[a + 1] - c.times[a], u = (time - c.times[a]) / dt;
        float4 right = c.values[cubic ? 3 * (a + 1) + 1 : a + 1];
        if (cubic)
        {
            float u2 = u * u, u3 = u2 * u;
            return left * (2 * u3 - 3 * u2 + 1) + c.values[3 * a + 2] * (dt * (u3 - 2 * u2 + u)) +
                right * (-2 * u3 + 3 * u2) + c.values[3 * (a + 1)] * (dt * (u3 - u2));
        }
        if (c.path == ChannelPath::Rotation)
        {
            auto q = slerp(quat(left.x, left.y, left.z, left.w), quat(right.x, right.y, right.z, right.w), u);
            return {q.x, q.y, q.z, q.w};
        }
        return mix(left, right, u);
    }
    void SceneData::Evaluate(float seconds, int soloClip)
    {
        for (int i : order)
            nodes[i].pose = nodes[i].rest;
        auto apply = [&](int i, float local, float weight)
        {
            for (auto const& c : clips[i].channels)
            {
                auto& node = nodes[c.node];
                auto& p = node.pose;
                float4 v = Sample(c, local);
                switch (c.path)
                {
                case ChannelPath::Translation:
                    p.position = mix(p.position, float3(v) + node.animationTranslationOffset, weight);
                    break;
                case ChannelPath::Scale:
                    p.scale = mix(p.scale, float3(v) * node.animationScaleFactor, weight);
                    break;
                case ChannelPath::Rotation:
                    p.rotation = normalize(
                        slerp(p.rotation, node.animationRotationOffset * normalize(quat(v.x, v.y, v.z, v.w)), weight));
                    break;
                }
            }
        };
        if (soloClip >= 0)
            apply(soloClip, seconds, 1);
        else
            for (auto const& tr : tracks)
            {
                if (tr.mute)
                    continue;
                for (auto const& s : tr.strips)
                {
                    if (seconds < s.start || seconds > s.end || s.influence <= 0)
                        continue;
                    float span = s.clipEnd - s.clipStart, elapsed = (seconds - s.start) * s.rate;
                    if (span > 0)
                        apply(s.clip, s.clipStart + (s.cyclic ? std::fmod(elapsed, span) : std::min(elapsed, span)),
                              s.influence);
                }
            }
        for (int i : order)
        {
            auto& n = nodes[i];
            n.world = (n.parent < 0 ? mat4(1) : nodes[n.parent].world) * n.pose.Matrix();
        }
    }
    float Scene::Duration() const
    {
        float end = 0;
        for (auto const& tr : tracks)
            for (auto const& s : tr.strips)
                end = std::max(end, s.end);
        return end;
    }
    int Scene::FirstInstance(int node) const
    {
        auto it = std::find(instanceNodes.begin(), instanceNodes.end(), node);
        return it == instanceNodes.end() ? -1 : int(it - instanceNodes.begin());
    }
    bool Mesh::PackSkin(Skin const& binding, Vector<Node> const& nodes)
    {
        bool changed = palette.size() != binding.joints.size();
        palette.resize(binding.joints.size());
        mat4 invMesh = inverse(nodes[node].world);
        for (size_t i = 0; i < palette.size(); ++i)
        {
            mat4 matrix = invMesh * nodes[binding.joints[i]].world * binding.inverseBind[i];
            changed = changed || matrix != palette[i];
            palette[i] = matrix;
        }
        if (!changed)
            return false;
        packed.resize(source->vertices.size());
        for (size_t i = 0; i < source->vertices.size(); ++i)
        {
            auto v = source->vertices[i];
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
            packed[i] = FQVertex::Pack(v);
        }
        return true;
    }

    void Scene::Commit()
    {
        gpu->BeginDynamicUpdate();
        for (auto& m : meshes)
        {
            if (m.source->curve || UsesMeshlets(m) || (!m.initialUpload && m.skin < 0))
                continue;
            if (m.skin >= 0 && !m.PackSkin(skins[m.skin], nodes) && !m.initialUpload)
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
        uint32_t lightCount = 1;
        for (auto const& l : lights)
            lightCount += nodes[l.node].visible;
        auto visibleVolume = [&](SceneVolume const& v)
        {
            auto const& node = nodes[v.node];
            return node.visible && determinant(mat3(node.world)) != 0;
        };
        auto count = uint32_t(std::count_if(volumes.begin(), volumes.end(), visibleVolume));
        auto t = gpu->BeginScene(uint32_t(instanceNodes.size()), uint32_t(materials.size()), lightCount, true, count);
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
            if (uint32_t(instance.material) < materials.size())
            {
                auto const& material = materials[instance.material];
                uint32_t const texture = material.baseColorTexture;
                bool const opaqueAlpha = texture == UINT32_MAX || textures[texture].opaqueAlpha;
                if (mesh.source->curve || (material.baseColorFactor.w >= 1.0f && opaqueAlpha))
                    t.instances[idx].type |= to_integer(GSInstanceFlagsBits::Opaque);
            }
            t.instanceMotionIDs[idx++] = instance.motionID;
        }
        bool mapped = useEnvironmentMap && gpu->HasEnvironmentMap();
        t.lights[0] =
            GSLight{.flags = kGSLightTypeEnvironment | (mapped ? to_integer(GSLightFlagsBits::EnvironmentMap) : 0u),
                    .color = mapped ? environmentTint : environment,
                    .power = environmentPower,
                    .params = {environmentAzimuth, 0, 0, 0}};
        size_t lightIndex = 1;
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
            t.lights[lightIndex++] = l;
        }
        gpu->EndScene(t, emissiveNEE ? to_integer(kDefaultGPUSceneUpdateFlags) : 0u);
        ++revision;
    }
} // namespace Editor
