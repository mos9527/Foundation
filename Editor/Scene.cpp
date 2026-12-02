#include "Scene.hpp"
#include <Math/Quantize.hpp>
#include <algorithm>
#include <cmath>
#include <glm/gtx/matrix_decompose.hpp>
#include <glm/gtx/quaternion.hpp>

namespace Editor
{
    mat4 Transform::Matrix() const
    {
        return glm::translate(mat4(1), position) * glm::mat4_cast(rotation) * glm::scale(mat4(1), scale);
    }
    Transform Transform::FromMatrix(mat4 const& value)
    {
        Transform t;
        float3 skew;
        float4 perspective;
        glm::decompose(value, t.scale, t.rotation, t.position, skew, perspective);
        t.rotation = normalize(t.rotation);
        return t;
    }
    Transform Node::RestAtOrigin(float3 parentOrigin) const
    {
        auto transform = rest;
        transform.position += transform.rotation * (transform.scale * origin) - parentOrigin;
        return transform;
    }
    void Node::SetRestAtOrigin(Transform transform, float3 parentOrigin)
    {
        transform.position += parentOrigin - transform.rotation * (transform.scale * origin);
        rest = transform;
    }
    void Node::AlignPose(Transform const& local)
    {
        auto shift = local.position - pose.position;
        auto turn = normalize(local.rotation * inverse(pose.rotation));
        rest.position += shift;
        rest.rotation = normalize(turn * rest.rotation);
        // Apply the same edit to sampled poses so playback retains the camera's motion.
        animationTranslationOffset += shift;
        animationRotationOffset = normalize(turn * animationRotationOffset);
    }
    Scene::Scene(RHIDevice* device, JobSystem* jobs) :
        gpu(ConstructUnique<GPUScene>(GLOBAL_ALLOC, device, jobs, GLOBAL_ALLOC, GPUSceneDesc{})),
        supportsMeshShaders(device->GetCapabilities().meshShaders)
    {
    }

    template <typename Fn>
    static void RemapTextures(GSMaterial& m, Fn remap)
    {
        for (auto field :
             {&GSMaterial::baseColorTexture, &GSMaterial::emissiveTexture, &GSMaterial::metallicRoughnessTexture,
              &GSMaterial::normalTexture, &GSMaterial::transmissionTexture, &GSMaterial::specularTexture,
              &GSMaterial::specularColorTexture, &GSMaterial::anisotropyTexture, &GSMaterial::sheenColorTexture,
              &GSMaterial::sheenRoughnessTexture, &GSMaterial::clearcoatTexture,
              &GSMaterial::clearcoatRoughnessTexture})
            if (m.*field != UINT32_MAX)
                m.*field = remap(m.*field);
    }
    void SceneData::Append(SceneData&& other)
    {
        const int nodeBase = int(nodes.size()), skinBase = int(skins.size()), clipBase = int(clips.size());
        const int materialBase = int(materials.size());
        const uint32_t textureBase = uint32_t(textures.size());
        for (auto& n : other.nodes)
            if (n.parent >= 0)
                n.parent += nodeBase;
        for (auto& i : other.order)
            i += nodeBase;
        for (auto& s : other.skins)
            for (auto& j : s.joints)
                j += nodeBase;
        for (auto& m : other.meshes)
        {
            m.node += nodeBase;
            m.material += materialBase;
            if (m.skin >= 0)
                m.skin += skinBase;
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
        append(order, other.order);
        append(meshes, other.meshes);
        append(volumes, other.volumes);
        append(materials, other.materials);
        append(materialNames, other.materialNames);
        append(textures, other.textures);
        append(skins, other.skins);
        append(clips, other.clips);
        append(tracks, other.tracks);
        append(cameras, other.cameras);
        append(lights, other.lights);
    }
    Vector<int> SceneData::DeleteSubtree(int root)
    {
        Vector<uint8_t> removed(nodes.size(), 0, GLOBAL_ALLOC);
        for (int i : order)
            removed[i] = i == root || (nodes[i].parent >= 0 && removed[nodes[i].parent]);

        // Keep node IDs stable. Surviving skins can still use a removed joint's last world transform.
        std::erase_if(order, [&](int i) { return removed[i]; });
        auto removedNode = [&](auto const& item) { return removed[item.node]; };
        std::erase_if(meshes, removedNode);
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
    bool Curve::Upload(GPUScene& gpu, GeometryHandle& geometry) const
    {
        size_t const bytesPerLeaf = 8 * sizeof(FCurveDOTSVertex) + 12 * sizeof(uint32_t) + sizeof(FCurveLeaf);
        if (leaves.empty() || leaves.size() > (UINT32_MAX - sizeof(GSCurveSet)) / bytesPerLeaf)
            return false;
        Vector<FCurveDOTSVertex> vertices(GLOBAL_ALLOC);
        Vector<uint32_t> indices(GLOBAL_ALLOC);
        vertices.reserve(8 * leaves.size());
        indices.reserve(12 * leaves.size());
        auto pack = [](float3 p)
        { return FCurveDOTSVertex{{quantizeFP16(p.x), quantizeFP16(p.y), quantizeFP16(p.z), 0}}; };
        // Two orthogonal quads per leaf. The shaders recover the leaf from vertexID / 8 or primitiveID / 4.
        constexpr float radiusScale = 1.1107207345f; // (pi/4) / sin(pi/4) for volume-compensated DOTS
        for (auto const& leaf : leaves)
        {
            float3 s, t;
            CoordinateSystem(normalize(leaf.p1 - leaf.p0), s, t);
            for (auto side : {s, t})
            {
                auto base = uint32_t(vertices.size());
                vertices.push_back(pack(leaf.p0 + side * (leaf.r0 * radiusScale)));
                vertices.push_back(pack(leaf.p1 + side * (leaf.r1 * radiusScale)));
                vertices.push_back(pack(leaf.p1 - side * (leaf.r1 * radiusScale)));
                vertices.push_back(pack(leaf.p0 - side * (leaf.r0 * radiusScale)));
                indices.insert(indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
            }
        }
        Vector<unsigned char> payload(GLOBAL_ALLOC);
        payload.reserve(leaves.size() * bytesPerLeaf);
        MemoryBlobSerializer serializer(payload);
        FSerializedCurve data{.bounds = bounds,
                              .vertices = serializer.AppendArray(vertices),
                              .indices = serializer.AppendArray(indices),
                              .leaves = serializer.AppendArray(leaves)};
        auto blobs = serializer.Deserializer();
        if (gpu.Upload(&blobs, data, geometry) != GPUScene::Result::InProgress)
            return false;
        gpu.Join();
        return gpu.Query(geometry) == GPUScene::Result::Ready;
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
        if (curve)
            return TransformBounds(curve->bounds, transform);
        auto bounds = FSerializedBounds::Empty();
        for (size_t i = 0; i < vertices.size(); ++i)
        {
            auto pos = vertices[i].position;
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
        for (auto const& mesh : meshes)
            if (mesh.node == node)
                bounds += mesh.Bounds(mat4(1));
        for (auto const& volume : volumes)
            if (volume.node == node)
                bounds += volume.Bounds(mat4(1));
        return (bounds.min + bounds.max) * .5f;
    }
    void SceneLight::SetType(uint32_t type)
    {
        light.flags = (light.flags & ~kGSLightTypeMask) | type;
        if (type == kGSLightTypeDisk || type == kGSLightTypeRect)
            light.params = {1, 1, 0, 0};
        else
            light.params = {type == kGSLightTypeDirectional ? radians(2.f) : .05f, 1, std::cos(radians(45.f)), 0};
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
    void Scene::Evaluate(float seconds, int soloClip)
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
                    p.scale = mix(p.scale, float3(v), weight);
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
    bool Scene::Upload(String& error, float time, int soloClip)
    {
        if (meshes.empty() && volumes.empty())
        {
            error = "The scene contains no supported geometry or volumes.";
            return false;
        }
        if (lights.empty())
        {
            int node = int(nodes.size());
            nodes.push_back({.name = "Key light",
                             .rest = {.rotation = glm::rotation(float3(0, 0, -1), normalize(float3(-.6f, -1, -.4f)))}});
            order.push_back(node);
            lights.push_back({node,
                              {.flags = kGSLightTypeDirectional | to_integer(GSLightFlagsBits::UseShadow),
                               .color = {1, .91f, .78f},
                               .power = 3}});
        }
        textureHandles.resize(textures.size());
        for (size_t i = 0; i < textures.size(); ++i)
            if (gpu->Upload(*textures[i].image, textureHandles[i]) != GPUScene::Result::Ready)
            {
                error = "Could not upload scene textures.";
                return false;
            }
        if (!volumes.empty())
            gpu->GetTexture3DPool()->Reserve(
                uint32_t(gpu->GetTexture3DPool()->GetStats().activeBindings + volumes.size()));
        for (auto& volume : volumes)
        {
            volume.texture = {};
            if (gpu->Upload(*volume.density, volume.texture, nodes[volume.node].name.c_str()) !=
                GPUScene::Result::Ready)
            {
                error = Format("Could not upload the baked density for {}.", nodes[volume.node].name);
                return false;
            }
        }
        if (environmentMap && gpu->UploadEnvironmentMap(*environmentMap) != GPUScene::Result::Ready)
        {
            error = "Could not upload the environment map.";
            return false;
        }
        for (auto& m : meshes)
        {
            if (m.curve)
            {
                if (!m.curve->Upload(*gpu, m.geometry))
                {
                    error = Format("Could not upload curves for {}.", nodes[m.node].name);
                    return false;
                }
                continue;
            }
            if (UsesMeshlets(m))
            {
                FImportedMesh mesh(GLOBAL_ALLOC);
                mesh.vertices = m.vertices;
                mesh.lods.emplace_back(GLOBAL_ALLOC).indices = m.indices;
                mesh.Optimize();
                mesh.ClusterizeDAG();
                mesh.Quantize();
                if (gpu->Upload(mesh, m.geometry) != GPUScene::Result::Ready)
                {
                    error = Format("Could not upload meshlets for {}.", nodes[m.node].name);
                    return false;
                }
                continue;
            }
            if (gpu->Allocate(uint32_t(m.vertices.size()), uint32_t(m.indices.size()), m.geometry, false,
                              m.skin >= 0 ? GPUScene::GeometryHistory::KeepPositionHistory
                                          : GPUScene::GeometryHistory::None) != GPUScene::Result::Ready)
            {
                error = "Insufficient GPU memory for mesh geometry.";
                return false;
            }
            m.packed.resize(m.vertices.size());
        }
        Evaluate(time, soloClip);
        Commit(true);
        return true;
    }
    void Scene::Commit(bool initial)
    {
        gpu->BeginDynamicUpdate();
        for (auto& m : meshes)
        {
            if (m.curve || UsesMeshlets(m) || (!initial && m.skin < 0))
                continue;
            auto& palette = m.palette;
            palette.clear();
            if (m.skin >= 0)
            {
                auto const& s = skins[m.skin];
                mat4 invMesh = inverse(nodes[m.node].world);
                for (size_t i = 0; i < s.joints.size(); i++)
                    palette.push_back(invMesh * nodes[s.joints[i]].world * s.inverseBind[i]);
            }
            for (size_t i = 0; i < m.vertices.size(); i++)
            {
                auto v = m.vertices[i];
                if (!palette.empty())
                {
                    auto j = m.joints[i];
                    auto w = m.weights[i];
                    mat4 d = palette[j.x] * w.x + palette[j.y] * w.y + palette[j.z] * w.z + palette[j.w] * w.w;
                    v.position = float3(d * float4(v.position, 1));
                    mat3 linear(d);
                    if (std::abs(determinant(linear)) > 1e-8f)
                    {
                        v.normal = normalize(transpose(inverse(linear)) * v.normal);
                        v.tangent = normalize(linear * v.tangent);
                    }
                }
                m.packed[i] = FQVertex::Pack(v);
            }
            gpu->UpdateDynamicMeshCPU(m.geometry, {m.packed.data(), m.packed.size()},
                                      initial ? Span<const uint32_t>{m.indices.data(), m.indices.size()}
                                              : Span<const uint32_t>{});
        }
        gpu->EndDynamicUpdate();
        instanceNodes.clear();
        for (auto const& m : meshes)
            if (nodes[m.node].visible)
                instanceNodes.push_back(m.node);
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
        for (size_t i = 0; i < meshes.size(); i++)
        {
            auto const& m = meshes[i];
            if (!nodes[m.node].visible)
                continue;
            auto tr = Transform::FromMatrix(nodes[m.node].world);
            t.instances[idx] = GSInstance{.transform = tr.position,
                                          .rotation = tr.rotation,
                                          .scale = tr.scale,
                                          .materialIndex = uint32_t(m.material),
                                          .resourceIndex = m.geometry.index};
            if (uint32_t(m.material) < materials.size())
            {
                auto const& material = materials[m.material];
                uint32_t const texture = material.baseColorTexture;
                bool const opaqueAlpha = texture == UINT32_MAX || textures[texture].opaqueAlpha;
                if (m.curve || (material.baseColorFactor.w >= 1.0f && opaqueAlpha))
                    t.instances[idx].type |= to_integer(GSInstanceFlagsBits::Opaque);
            }
            t.instanceMotionIDs[idx++] = m.geometry.index;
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
