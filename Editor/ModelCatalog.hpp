#pragma once
#include <Asset/Scene.hpp>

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
        Vector<size_t> members{GLOBAL_ALLOC};
        String uri;
    };

    struct ModelCatalog
    {
        String revision;
        size_t defaultScene{};
        Vector<String> nodeKeys{GLOBAL_ALLOC};
        bool hasNodeKeys{}, hasWeightChannels{};
        Vector<ModelPart> parts{GLOBAL_ALLOC};
        ModelPart const* Find(String const& id) const;
        ModelPart const* At(PartType type, size_t index) const;
        String Encode() const;
        static SharedPtr<const ModelCatalog> Decode(StringView text);
        static SharedPtr<const ModelCatalog> Read(char const* path, String const& revision,
                                                  ModelCatalog const* previous, String& error);
    };
} // namespace Editor
