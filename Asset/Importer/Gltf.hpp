#pragma once
#include <Asset/Scene.hpp>
#include <atomic>
namespace Asset
{
    bool ImportGltf(char const* path, FImportedScene& out, String& error, std::atomic_bool const* cancel = nullptr);
    SharedPtr<FTexture> DecodeEnvironmentMap(Span<const unsigned char> bytes);
} // namespace Asset
