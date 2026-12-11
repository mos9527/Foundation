#pragma once
#include <Core/Container.hpp>
#include <filesystem>
#include <functional>

namespace Editor
{
    // The caller owns the closed temporary file and removes it after this call.
    // An empty diagnostic means the complete product is available at destination.
    Foundation::Core::String InstallCacheFile(std::filesystem::path const& temp,
                                              std::filesystem::path const& destination,
                                              std::function<bool()> const& validExisting);
}
