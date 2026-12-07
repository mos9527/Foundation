#pragma once
#include <Asset/Scene.hpp>
#include <memory>

namespace Editor
{
    enum class PartType
    {
        Scene,
        Mesh,
        Material,
        Texture,
        Skin,
        Clip,
        Image,
        Primitive
    };
    inline constexpr char const* partNames[] = {"Scene", "Mesh",           "Material", "Texture",
                                                "Skin",  "Animation Clip", "Image",    "Primitive"};

    struct ModelPart
    {
        PartType type{};
        String id, name, key, detail;
        // Source indices are valid only for this revision. Documents store local IDs.
        size_t index{};
        std::vector<size_t> members;
        String uri;
    };

    struct ModelCatalog
    {
        String revision;
        size_t defaultScene{};
        std::vector<std::string> nodeKeys;
        bool hasNodeKeys{};
        std::vector<ModelPart> parts;
        ModelPart const* Find(String const& id) const;
        ModelPart const* At(PartType type, size_t index) const;
        String Encode() const;
        static std::shared_ptr<const ModelCatalog> Decode(std::string const& text);
        static std::shared_ptr<const ModelCatalog> Read(char const* path, String const& revision,
                                                        ModelCatalog const* previous, String& error);
    };
} // namespace Editor
