#pragma once
#include "DocumentCodec.hpp"

namespace Editor
{
    struct MeshUsage
    {
        bool rigid{}, skinned{}, lightmap{};
        String revision; // Content ID recorded when the source mesh was imported.
    };
    bool WriteCookedGeometry(DocumentIO::Writer& writer, Asset::Mesh const& source, MeshUsage usage);
    bool ReadCookedGeometry(DocumentIO::Reader& reader, Asset::Mesh& source, SharedPtr<const CookedGeometry>& geometry,
                            bool trustedLibrary = false);
} // namespace Editor
