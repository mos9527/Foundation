#include <Renderer/Postprocess.hpp>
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
            auto domain = Postprocess::ViewLUTDomain::SDR;
            sdrViewLUT = int(Postprocess::MatchViewLUTIndex(domain, label.substr(0, split), look,
                                                            Postprocess::GetDefaultViewLUTIndex(domain)));
        }
        Vector<uint32_t> uses(imported.meshes.size(), 0, GLOBAL_ALLOC);
        for (auto const& instance : imported.instances)
            ++uses[instance.mesh];
        for (auto const& instance : imported.instances)
        {
            auto& mesh = meshes.emplace_back();
            auto& src = imported.meshes[instance.mesh];
            if (--uses[instance.mesh])
                static_cast<Asset::Mesh&>(mesh) = src;
            else
                static_cast<Asset::Mesh&>(mesh) = std::move(src);
            mesh.node = instance.node;
            mesh.skin = instance.skin;
            mesh.material = instance.material;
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
