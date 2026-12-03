#pragma once
#include <Asset/Scene.hpp>
#include <atomic>
namespace Asset
{
    // The caller participates in decoding and must be outside the optional worker pool.
    bool ImportGltf(char const* path, FImportedScene& out, String& error, std::atomic_bool const* cancel = nullptr,
                    Foundation::Core::JobSystem* workers = nullptr);
    SharedPtr<FTexture> DecodeEnvironmentMap(Span<const unsigned char> bytes);
} // namespace Asset
