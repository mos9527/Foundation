/**
 * @file
 * @brief Cook meshes and pack their cluster hierarchies.
 * @note References:
 *  - NVIDIA vk_lod_clusters, on hit-based geometry streaming and group residency
 *    - https://github.com/nvpro-samples/vk_lod_clusters
 *    - https://github.com/nvpro-samples/vk_lod_clusters/blob/5da505b45074243de8656f8f05ae63b64cec2211/docs/hitbased_streaming.md#results-and-limitations
 *    - https://github.com/nvpro-samples/vk_lod_clusters/blob/5da505b45074243de8656f8f05ae63b64cec2211/docs/streaming.md#runtime
 *  - meshoptimizer cluster LOD construction and traversal examples
 *    - https://github.com/zeux/meshoptimizer/blob/a6ecc73c094bdd5d09644f9286bbf25134853679/demo/clusterlod.h#L139-L184
 *    - https://github.com/zeux/meshoptimizer/blob/a6ecc73c094bdd5d09644f9286bbf25134853679/demo/nanite.cpp#L42-L67
 */

#pragma once
#include <Asset/Scene.hpp>

namespace Asset
{
    FImportedMesh CookRigidMesh(Mesh const& source, Allocator* alloc = GLOBAL_ALLOC);
    // Optimize, cluster and quantize a triangle mesh into GPU-ready CPU storage.
    Pair<FSerializedMesh, Vector<unsigned char>> PackMesh(Mesh const& source, Allocator* alloc = GLOBAL_ALLOC);
} // namespace Asset
