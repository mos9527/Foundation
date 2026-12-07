#pragma once
#include <cstdint>

namespace Editor
{
    inline constexpr char assetPayload[] = "Foundation.Asset";
    struct DraggedAsset
    {
        uint64_t document;
        char source[37], part[37]; // Sidecar UUIDs. Catalog rows can move during a drag.
    };
} // namespace Editor
