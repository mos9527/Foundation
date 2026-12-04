#pragma once
#include <Asset/Scene.hpp>

namespace Asset
{
    FImportedMesh CookRigidMesh(Mesh const& source, Allocator* alloc = GLOBAL_ALLOC);
    // Optimize, cluster and quantize a triangle mesh into GPU-ready CPU storage.
    Pair<FSerializedMesh, Vector<unsigned char>> PackMesh(Mesh const& source, Allocator* alloc = GLOBAL_ALLOC);
} // namespace Asset
