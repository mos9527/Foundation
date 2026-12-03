#include "ViewLUTs.hpp"
#include "Scene.hpp"

namespace Editor
{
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
                if (instance.skin < 0)
                    rigidMeshes[instance.mesh] = mesh;
            }
            instances.push_back({instance.node, instance.material, mesh, nextMotionID++});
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
            v.density = textures[src.densityTexture].image;
        }
    }
} // namespace Editor
