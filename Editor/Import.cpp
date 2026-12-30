#include "ProjectLibrary.hpp"
#include "ViewLUTs.hpp"

namespace Editor
{
    void SceneData::TakeWorld(SceneData& source)
    {
        environment = source.environment;
        environmentTint = source.environmentTint;
        environmentPower = source.environmentPower;
        environmentAzimuth = source.environmentAzimuth;
        environmentMap = std::move(source.environmentMap);
        environmentAsset = std::move(source.environmentAsset);
        useEnvironmentMap = source.useEnvironmentMap;
        environmentUseShadow = source.environmentUseShadow;
        environmentSunMode = source.environmentSunMode;
        environmentSunThreshold = source.environmentSunThreshold;
        environmentSunAngle = source.environmentSunAngle;
        probeSunSource = source.probeSunSource;
        probeSunNodeID = source.probeSunNodeID;
        mainLightSource = source.mainLightSource;
        mainLightID = source.mainLightID;
        exposure = source.exposure;
        sdrView = std::move(source.sdrView);
        sdrViewLUT = source.sdrViewLUT;
    }

    // The cache holds all scenes. Build an instance with only its reachable resources before GPU upload.
    bool ProjectLibrary::Instantiate(ModelCatalog const& catalog, String const& localID, SceneData& model,
                                     String& error)
    {
        auto* part = localID.empty() ? catalog.At(PartType::Scene, catalog.defaultScene) : catalog.Find(localID);
        if (!part ||
            (part->type != PartType::Scene && part->type != PartType::Mesh && part->type != PartType::Material))
        {
            error = "Selected sub-asset is missing or cannot be placed. Refresh Assets and choose another.";
            return false;
        }

        SceneData out;
        out.name = part->name;
        if (localID.empty())
            out.TakeWorld(model);
        Vector<int> materials(model.materials.size(), -1, GLOBAL_ALLOC);
        Vector<uint32_t> textures(model.textures.size(), UINT32_MAX, GLOBAL_ALLOC);
        auto copyMaterial = [&](size_t index)
        {
            auto& material = materials[index];
            if (material >= 0)
                return material;
            material = int(out.materials.size());
            out.materialNames.push_back(model.materialNames[index]);
            out.materialIDs.push_back(model.materialIDs[index]);
            auto& row = out.materials.emplace_back(model.materials[index]);
            RemapTextures(row,
                          [&](uint32_t source)
                          {
                              auto& target = textures[source];
                              if (target == UINT32_MAX)
                              {
                                  target = uint32_t(out.textures.size());
                                  out.textures.push_back(model.textures[source]);
                              }
                              return target;
                          });
            return material;
        };
        if (part->type == PartType::Material)
        {
            // Row zero is the importer's fallback material for primitives without a binding.
            if (model.materials.empty() || part->index >= model.materials.size() - 1)
            {
                error = "Material is missing from the model template.";
                return false;
            }
            copyMaterial(part->index + 1);
            model = std::move(out);
            return true;
        }
        const bool meshOnly = part->type == PartType::Mesh;
        Vector<int> nodes(model.nodes.size(), -1, GLOBAL_ALLOC);
        Vector<int> skins(model.skins.size(), -1, GLOBAL_ALLOC);
        Vector<bool> include(nodes.size(), false, GLOBAL_ALLOC);
        int meshNode = -1;
        if (meshOnly)
        {
            int skin = -1;
            const auto prefix = part->id + "/";
            for (auto const& instance : model.instances)
                if (auto const& mesh = model.meshes[instance.mesh]; mesh.part.starts_with(prefix))
                {
                    if (meshNode >= 0 && skin != mesh.skin && instance.node != meshNode)
                    {
                        error = "This mesh has multiple skin bindings. Add a scene to choose its authored rig.";
                        return false;
                    }
                    if (meshNode < 0)
                    {
                        meshNode = instance.node;
                        skin = mesh.skin;
                    }
                }
            if (meshNode < 0)
            {
                error = "This mesh has no supported primitives.";
                return false;
            }
            include[meshNode] = true;
        }
        else
        {
            for (size_t root : part->members)
            {
                if (root >= nodes.size() || model.nodes[root].parent >= 0)
                {
                    error = "Invalid scene root in the model catalog.";
                    return false;
                }
                include[root] = true;
            }
            for (int i : model.order)
                if (int parent = model.nodes[i].parent; parent >= 0)
                    include[i] = include[parent];
        }
        for (auto const& instance : model.instances)
        {
            auto skin = model.meshes[instance.mesh].skin;
            if (!include[instance.node] || skin < 0 || skins[skin] >= 0)
                continue;
            skins[skin] = int(out.skins.size());
            out.skins.push_back(model.skins[skin]);
        }
        const auto visible = include;
        auto keepAncestors = [&](int index)
        {
            for (int i = index; i >= 0; i = model.nodes[i].parent)
                include[i] = true;
        };
        if (meshOnly && !out.skins.empty())
            keepAncestors(meshNode);
        for (auto const& skin : out.skins)
            for (int joint : skin.joints)
                keepAncestors(joint);
        for (int i : model.order)
        {
            if (!include[i])
                continue;
            nodes[i] = int(out.nodes.size());
            out.order.push_back(nodes[i]);
            auto& node = out.nodes.emplace_back(model.nodes[i]);
            if (node.parent >= 0)
                node.parent = nodes[node.parent];
            if (meshOnly && out.skins.empty())
                node = Node{.name = part->name, .shapeKeys = std::move(node.shapeKeys)};
        }
        for (auto& skin : out.skins)
        {
            if (skin.root >= 0)
                skin.root = nodes[skin.root];
            skin.animatorRoot = -1; // Derive the driver from this placement and its included clips.
            for (auto& joint : skin.joints)
                joint = nodes[joint];
        }

        const uint64_t anchor = out.nodes.empty() ? 0 : out.nodes.front().documentID;
        for (auto& node : out.nodes)
            if (!node.assetID.empty())
                node.instanceRoot = anchor;

        Vector<int> meshes(model.meshes.size(), -1, GLOBAL_ALLOC);
        for (auto instance : model.instances)
        {
            if (!visible[instance.node])
                continue;
            instance.node = nodes[instance.node];
            auto& mesh = meshes[instance.mesh];
            if (mesh < 0)
            {
                mesh = int(out.meshes.size());
                auto& row = out.meshes.emplace_back(std::move(model.meshes[instance.mesh]));
                row.node = instance.node;
                if (row.skin >= 0)
                    row.skin = skins[row.skin];
            }
            instance.mesh = mesh;
            instance.material = copyMaterial(instance.material);
            instance.motionID = out.nextMotionID++;
            out.instances.push_back(instance);
        }
        if (!meshOnly)
        {
            auto copyAttached = [&](auto const& input, auto& output)
            {
                for (auto item : input)
                    if (visible[item.node])
                    {
                        item.node = nodes[item.node];
                        output.push_back(std::move(item));
                    }
            };
            copyAttached(model.cameras, out.cameras);
            copyAttached(model.lights, out.lights);
            copyAttached(model.volumes, out.volumes);
            Vector<int> clips(model.clips.size(), -1, GLOBAL_ALLOC);
            for (size_t i = 0; i < model.clips.size(); ++i)
            {
                auto& clip = model.clips[i];
                clip.targetRoot = anchor;
                clip.filtered =
                    std::erase_if(clip.channels, [&](auto const& channel) { return nodes[channel.node] < 0; }) != 0;
                if (clip.channels.empty())
                    continue;
                for (auto& channel : clip.channels)
                    channel.node = nodes[channel.node];
                clips[i] = int(out.clips.size());
                out.clips.push_back(std::move(clip));
            }
            for (auto& track : model.tracks)
            {
                std::erase_if(track.strips, [&](auto const& strip) { return clips[strip.clip] < 0; });
                if (track.strips.empty())
                    continue;
                for (auto& strip : track.strips)
                    strip.clip = clips[strip.clip];
                out.tracks.push_back(std::move(track));
            }
            out.MigrateTimeline();
        }
        out.MigrateArmatures(true);
        model = std::move(out);
        return true;
    }

    bool ProjectLibrary::AssignMaterial(SceneData& scene, uint64_t slotID, SceneData& material,
                                        DocumentHistory& history)
    {
        auto slot = std::ranges::find(scene.instances, slotID, &SceneMeshInstance::documentID);
        if (!slotID || slot == scene.instances.end() || material.materials.size() != 1)
            return false;
        Vector<uint32_t> textures(GLOBAL_ALLOC);
        for (auto& texture : material.textures)
        {
            auto match = std::ranges::find_if(scene.textures,
                                              [&](auto const& other)
                                              {
                                                  return !texture.assetID.empty() && texture.assetID == other.assetID &&
                                                      texture.part == other.part &&
                                                      texture.sourceRevision == other.sourceRevision &&
                                                      texture.image->GetFormat() == other.image->GetFormat();
                                              });
            textures.push_back(uint32_t(match - scene.textures.begin()));
            if (match == scene.textures.end())
            {
                texture.documentID = history.AllocateID();
                scene.textures.push_back(std::move(texture));
            }
        }
        slot->material = int(scene.materials.size());
        auto& copy = scene.materials.emplace_back(material.materials.front());
        RemapTextures(copy, [&](uint32_t index) { return textures[index]; });
        scene.materialIDs.push_back(history.AllocateID());
        scene.materialNames.push_back(material.name);
        return true;
    }

    void SceneData::Adopt(Asset::FImportedScene&& imported)
    {
        static_cast<Asset::SceneContents&>(*this) = std::move(imported);
        if (!sdrView.empty())
        {
            StringView label(sdrView);
            if (label.starts_with("SDR / "))
                label.remove_prefix(6);
            auto split = label.find(" / ");
            auto look = split == StringView::npos ? StringView{} : label.substr(split + 3);
            auto domain = ViewLUTDomain::SDR;
            sdrViewLUT = int(MatchViewLUTIndex(domain, label.substr(0, split), look, GetDefaultViewLUTIndex(domain)));
        }
        Vector<SharedPtr<const Asset::Mesh>> sources(GLOBAL_ALLOC);
        sources.reserve(imported.meshes.size());
        for (auto& src : imported.meshes)
            sources.push_back(ConstructShared<Asset::Mesh>(GLOBAL_ALLOC, std::move(src)));
        Vector<uint32_t> rigidMeshes(sources.size(), UINT32_MAX, GLOBAL_ALLOC);
        instances.reserve(imported.instances.size());
        for (auto const& instance : imported.instances)
        {
            uint32_t mesh = rigidMeshes[instance.mesh];
            if (instance.skin >= 0 || mesh == UINT32_MAX)
            {
                mesh = uint32_t(meshes.size());
                meshes.push_back({.source = sources[instance.mesh], .node = instance.node, .skin = instance.skin});
                if (!meshes.back().Deformable())
                    rigidMeshes[instance.mesh] = mesh;
            }
            instances.push_back({instance.node, instance.material, mesh, nextMotionID++, 0, !meshes[mesh].Deformable()});
        }
        for (auto const& src : imported.volumes)
        {
            auto& v = volumes.emplace_back();
            v.node = src.node;
            v.medium.boundsMin = src.boundsMin;
            v.medium.boundsMax = src.boundsMax;
            v.medium.maxDensity = src.maxDensity;
            v.medium.densityScale = src.densityScale;
            v.medium.albedo = src.albedo;
            v.medium.anisotropy = src.anisotropy;
            v.medium.emissionColor = src.emissionColor;
            v.medium.selfShadowing = true; // New imports only. Documents and rebakes preserve the artist's choice.
            v.density = textures[src.densityTexture].image;
        }
        // Importers append volume grids after material textures. Only the
        // volume upload path owns 3D images once their references are resolved.
        while (!textures.empty() && textures.back().image &&
               textures.back().image->GetDimension() == RHITextureDimension::E3D)
            textures.pop_back();
    }
} // namespace Editor
