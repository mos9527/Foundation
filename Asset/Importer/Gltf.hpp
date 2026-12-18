#pragma once
#include <Asset/Scene.hpp>
#include <atomic>
namespace Asset
{
    // Decoded relative paths for external buffers, images and environment maps.
    bool GltfDependencies(char const* path, Vector<String>& paths, String& error);
    SharedPtr<FTexture> DecodeColorTexture(Span<const unsigned char> bytes, bool gamma, bool& opaque);
    // Return true when the project supplied the image or handled its diagnostic.
    struct GltfImportContext
    {
        std::function<bool(SceneTexture&, bool gamma)> color;
        std::function<bool(String const& uri, SharedPtr<FTexture>&)> environment;
        // Project imports prepare all scenes in one template. Indices address this source revision only.
        Vector<String> imageIDs{GLOBAL_ALLOC};
        Vector<Vector<String>> primitiveIDs{GLOBAL_ALLOC};
    };
    // The caller participates in decoding and must be outside the optional worker pool.
    bool ImportGltf(char const* path, FImportedScene& out, String& error, std::atomic_bool const* cancel = nullptr,
                    Foundation::Core::JobSystem* workers = nullptr, GltfImportContext const* project = nullptr);
    SharedPtr<FTexture> DecodeEnvironmentMap(Span<const unsigned char> bytes);
} // namespace Asset
