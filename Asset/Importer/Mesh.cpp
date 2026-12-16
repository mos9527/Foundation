#include <meshoptimizer.h>
#include <glm/gtc/packing.hpp>
#define CLUSTERLOD_IMPLEMENTATION
#include <clusterlod.h>
#include "Mesh.hpp"
template <typename Vertex, typename Index>
void OptimizeVertexIndex(Vector<Vertex>& vertices, Vector<Index>& indices)
{
    Vector<uint32_t> remap(vertices.size(), vertices.get_allocator());
    size_t unique = meshopt_generateVertexRemap(remap.data(), indices.data(), indices.size(), vertices.data(),
                                                vertices.size(), sizeof(Vertex));
    meshopt_remapVertexBuffer(vertices.data(), vertices.data(), vertices.size(), sizeof(Vertex), remap.data());
    meshopt_remapIndexBuffer(indices.data(), indices.data(), indices.size(), remap.data());
    vertices.resize(unique);
    meshopt_optimizeVertexCache(indices.data(), indices.data(), indices.size(), vertices.size());
    meshopt_optimizeVertexFetch(vertices.data(), indices.data(), indices.size(), vertices.data(), vertices.size(),
                                sizeof(Vertex));
}

// -- simplify
template <typename Vertex, typename Index>
float GenerateLOD(Vector<Index>& outIndices, Span<const Vertex> vertices, Span<const Index> indices,
                  const float lodScale)
{
    const float normalWeight = 0.5f;
    const float attrWeights[3] = {normalWeight, normalWeight, normalWeight};
    auto targetIndexCount = static_cast<uint32_t>(ceilf(indices.size() * lodScale));
    outIndices.resize(indices.size());
    float actualError;
    size_t lodSize =
        meshopt_simplifyWithAttributes(outIndices.data(), indices.data(), indices.size(),
                                       reinterpret_cast<const float*>(&vertices[0]), vertices.size(), sizeof(Vertex),
                                       &vertices[0].normal.x, sizeof(Vertex), attrWeights, 3, nullptr, targetIndexCount,
                                       1e-1f, // max error
                                       0, // options
                                       &actualError);
    outIndices.resize(lodSize);
    return actualError;
}

// -- clusterize
template <typename Vertex, typename Index>
void BuildMeshlets(Vector<FMeshlet>& outMeshlet, Vector<Index>& outMeshletVertices,
                   Vector<uint8_t>& outMeshletTriangles, Span<const Vertex> vertices, Span<const Index> indices)
{
    size_t maxMeshlets = meshopt_buildMeshletsBound(indices.size(), kMeshletMaxVertices, kMeshletMaxTriangles);
    // Worst bounds
    outMeshletVertices.resize(maxMeshlets * kMeshletMaxVertices);
    outMeshletTriangles.resize(maxMeshlets * kMeshletMaxTriangles);
    Vector<meshopt_Meshlet> meshoptMeshlets(maxMeshlets, outMeshlet.get_allocator());
    size_t meshlets =
        meshopt_buildMeshlets(meshoptMeshlets.data(), outMeshletVertices.data(), outMeshletTriangles.data(),
                              indices.data(), indices.size(), reinterpret_cast<const float*>(&vertices[0]),
                              vertices.size(), sizeof(Vertex), kMeshletMaxVertices, kMeshletMaxTriangles,
                              0.25f // As recommended by the docs
        );
    meshoptMeshlets.resize(meshlets);
    {
        const auto& [vertexOffset, triangleOffset, vertexCount, triangleCount] = meshoptMeshlets.back();
        outMeshletVertices.resize(vertexOffset + vertexCount);
        outMeshletTriangles.resize(triangleOffset + triangleCount * 3);
    }
    // Cone culling bounds
    outMeshlet.resize(meshoptMeshlets.size());
    for (size_t i = 0; i < meshoptMeshlets.size(); ++i)
    {
        auto& dst = outMeshlet[i];
        auto& src = meshoptMeshlets[i];
        dst.group = 0u;
        dst.vtxOffset = src.vertex_offset;
        dst.triOffset = src.triangle_offset;
        dst.vtxCount = src.vertex_count;
        dst.triCount = src.triangle_count;
        meshopt_Bounds bounds = meshopt_computeMeshletBounds(
            &outMeshletVertices[src.vertex_offset], &outMeshletTriangles[src.triangle_offset], src.triangle_count,
            reinterpret_cast<const float*>(&vertices[0]), vertices.size(), sizeof(Vertex));
        dst.centerRadius = float4(bounds.center[0], bounds.center[1], bounds.center[2], bounds.radius);
        dst.coneAxisAngle = float4(bounds.cone_axis[0], bounds.cone_axis[1], bounds.cone_axis[2], bounds.cone_cutoff);
        dst.coneApex = float3(bounds.cone_apex[0], bounds.cone_apex[1], bounds.cone_apex[2]);
    }
}

void FImportedMesh::SimplifyLOD(int levels, float scale)
{
    CHECK_MSG(lods.size() == 1, "LOD already populated");
    for (int i = 1; i < levels; i++)
    {
        lods.emplace_back(lods.get_allocator().mResource);
        GenerateLOD<FVertex, uint32_t>(lods[i].indices, vertices, lods[i - 1].indices, scale);
    }
}
// TODO clodBuildHierarchy
struct DAGCluster
{
    uint32_t group{~0u}; // ID of the FLODGroup this cluster belongs to
    uint32_t refined{~0u}; // ID of the FLODGroup (with more triangles) that produced this cluster during
    // simplification (parent). ~0u if original geometry
    Vector<uint32_t> indices;
    DAGCluster(Allocator* alloc) : indices(alloc) {}
};
void FImportedMesh::ClusterizeDAG()
{
    clodConfig config = clodDefaultConfig(kMeshletMaxTriangles);
    config.max_vertices = kMeshletMaxVertices;
    // Keep chart discontinuities through simplification, including permissive LODs.
    struct Attributes
    {
        float3 normal, tangent;
        float sign;
        float2 uv, uv1;
    };
    Vector<Attributes> attributes(vertices.get_allocator().mResource);
    if (!uv1.empty())
    {
        CHECK(uv1.size() == vertices.size());
        attributes.reserve(vertices.size());
        for (size_t i = 0; i < vertices.size(); ++i)
        {
            auto& v = vertices[i];
            attributes.push_back({v.normal, v.tangent, v.bitangentSign, v.uv, glm::unpackUnorm2x16(uv1[i])});
        }
        config.simplify_fallback_sloppy = false;
    }
    const float attribute_weights[11] = {/* normal */ 0.5f, 0.5f, 0.5f, /* tangent */ 0.5f, 0.5f, 0.5f,
                                        /* bitangent sign */ 0.5f, /* uv */ 1.0f, 1.0f, /* uv1 */ 1.0f, 1.0f};
    clodMesh mesh{.indices = lods[0].indices.data(),
                  .index_count = lods[0].indices.size(),
                  .vertex_count = vertices.size(),
                  .vertex_positions = reinterpret_cast<const float*>(&vertices[0].position),
                  .vertex_positions_stride = sizeof(FVertex),
                  .vertex_attributes = reinterpret_cast<const float*>(&vertices[0].normal),
                  .vertex_attributes_stride = sizeof(FVertex),
                  .attribute_weights = attribute_weights,
                  .attribute_count = 9};
    if (!attributes.empty())
    {
        mesh.vertex_attributes = &attributes.front().normal.x;
        mesh.vertex_attributes_stride = sizeof(Attributes);
        mesh.attribute_count = 11;
        mesh.attribute_protect_mask = 3u << 9;
    }
    Vector<DAGCluster> dagClusters(vertices.get_allocator().mResource);
    clodBuild(config, mesh,
              [&](clodGroup group, const clodCluster* clusters, size_t cluster_count) -> int
              {
                  size_t group_id = dag.groups.size();
                  dag.groups.push_back(FLODGroup{
                      .depth = group.depth,
                      .center = {group.simplified.center[0], group.simplified.center[1], group.simplified.center[2]},
                      .radius = group.simplified.radius,
                      .error = group.simplified.error});
                  for (size_t i = 0; i < cluster_count; i++)
                  {
                      auto& cluster = clusters[i];
                      auto& lvl = dagClusters.emplace_back(vertices.get_allocator().mResource);
                      lvl.group = group_id, lvl.refined = cluster.refined;
                      auto& ind = lvl.indices;
                      ind.insert(ind.end(), cluster.indices, cluster.indices + cluster.index_count);
                  }
                  return group_id; // recorded as refined IDs
              });
    // Done - build meshlets for each cluster
    size_t numIndices = 0;
    for (auto& cluster : dagClusters)
        numIndices += cluster.indices.size();
    // Worst bounds
    dag.meshletVtx.resize(numIndices), dag.meshletTri.resize(numIndices);
    uint32_t* vtx = dag.meshletVtx.data();
    uint8_t* tri = dag.meshletTri.data();
    dag.meshlets.reserve(dagClusters.size());
    for (auto& cluster : dagClusters)
    {
        FMeshlet meshlet{
            .group = cluster.group,
            .refined = cluster.refined,
            .vtxOffset = static_cast<uint32_t>(vtx - dag.meshletVtx.data()),
            .triOffset = static_cast<uint32_t>(tri - dag.meshletTri.data()),
        };
        size_t unique = clodLocalIndices(vtx, tri, cluster.indices.data(), cluster.indices.size());
        vtx += unique, tri += cluster.indices.size();
        meshlet.vtxCount = unique, meshlet.triCount = cluster.indices.size() / 3;
        // Compute bounds
        meshopt_Bounds bounds = meshopt_computeMeshletBounds(
            &dag.meshletVtx[meshlet.vtxOffset], &dag.meshletTri[meshlet.triOffset], meshlet.triCount,
            reinterpret_cast<const float*>(&vertices[0]), vertices.size(), sizeof(FVertex));
        meshlet.centerRadius = float4(bounds.center[0], bounds.center[1], bounds.center[2], bounds.radius);
        meshlet.coneAxisAngle =
            float4(bounds.cone_axis[0], bounds.cone_axis[1], bounds.cone_axis[2], bounds.cone_cutoff);
        meshlet.coneApex = float3(bounds.cone_apex[0], bounds.cone_apex[1], bounds.cone_apex[2]);
        dag.meshlets.push_back(meshlet);
    }

    struct TriangleKey
    {
        uint32_t v[3];
        bool operator<(TriangleKey const& other) const
        {
            if (v[0] != other.v[0])
                return v[0] < other.v[0];
            if (v[1] != other.v[1])
                return v[1] < other.v[1];
            return v[2] < other.v[2];
        }
        bool operator==(TriangleKey const& other) const
        {
            return v[0] == other.v[0] && v[1] == other.v[1] && v[2] == other.v[2];
        }
    };
    struct MeshletTriangleRef
    {
        TriangleKey key;
        uint32_t meshletOrdinal;
        uint32_t localTriangle;
    };
    struct PrimitiveRef
    {
        TriangleKey key;
        uint32_t primitive;
    };
    auto MakeKey = [](uint32_t a, uint32_t b, uint32_t c)
    {
        TriangleKey key{{a, b, c}};
        std::sort(key.v, key.v + 3);
        return key;
    };

    Vector<MeshletTriangleRef> meshletTriangles(vertices.get_allocator().mResource);
    for (uint32_t meshletIndex = 0; meshletIndex < dag.meshlets.size(); ++meshletIndex)
    {
        FMeshlet const& meshlet = dag.meshlets[meshletIndex];
        if (meshlet.refined != ~0u || meshlet.triCount == 0)
            continue;

        Vector<float> areas(vertices.get_allocator().mResource);
        areas.reserve(meshlet.triCount);
        uint32_t ordinal = static_cast<uint32_t>(dag.emissiveMeshlets.size());
        float totalArea = 0.0f;
        for (uint32_t triIndex = 0; triIndex < meshlet.triCount; ++triIndex)
        {
            uint32_t localOffset = meshlet.triOffset + triIndex * 3u;
            uint32_t i0 = dag.meshletVtx[meshlet.vtxOffset + dag.meshletTri[localOffset + 0u]];
            uint32_t i1 = dag.meshletVtx[meshlet.vtxOffset + dag.meshletTri[localOffset + 1u]];
            uint32_t i2 = dag.meshletVtx[meshlet.vtxOffset + dag.meshletTri[localOffset + 2u]];
            float area = 0.5f * length(cross(vertices[i1].position - vertices[i0].position,
                                             vertices[i2].position - vertices[i0].position));
            areas.push_back(area);
            totalArea += area;
            meshletTriangles.push_back({MakeKey(i0, i1, i2), ordinal, triIndex});
        }

        AliasTable alias(areas, vertices.get_allocator().mResource);
        FEmissiveMeshlet& emitter = dag.emissiveMeshlets.emplace_back();
        emitter.meshletIndex = meshletIndex;
        emitter.aliasOffset = static_cast<uint32_t>(dag.emissiveAliases.size());
        emitter.triCount = meshlet.triCount;
        emitter.area = totalArea;
        emitter.center = float3(meshlet.centerRadius);
        emitter.radius = meshlet.centerRadius.w;
        dag.emissiveAliases.insert(dag.emissiveAliases.end(), alias.mBins.begin(), alias.mBins.end());
    }

    uint32_t primitiveCount = static_cast<uint32_t>(lods[0].indices.size() / 3u);
    dag.emissivePrimitiveMap.assign(primitiveCount, ~0u);
    Vector<PrimitiveRef> primitives(vertices.get_allocator().mResource);
    primitives.reserve(primitiveCount);
    for (uint32_t primitive = 0; primitive < primitiveCount; ++primitive)
    {
        uint32_t const* tri = lods[0].indices.data() + primitive * 3u;
        primitives.push_back({MakeKey(tri[0], tri[1], tri[2]), primitive});
    }
    std::sort(meshletTriangles.begin(), meshletTriangles.end(),
              [](MeshletTriangleRef const& a, MeshletTriangleRef const& b) { return a.key < b.key; });
    std::sort(primitives.begin(), primitives.end(),
              [](PrimitiveRef const& a, PrimitiveRef const& b) { return a.key < b.key; });
    CHECK_MSG(meshletTriangles.size() == primitives.size(), "Original meshlets do not cover LOD0 triangles");
    for (uint32_t i = 0; i < primitives.size(); ++i)
    {
        CHECK_MSG(meshletTriangles[i].key == primitives[i].key, "Original meshlet triangle does not match LOD0");
        CHECK(meshletTriangles[i].meshletOrdinal < (1u << 24u));
        CHECK(meshletTriangles[i].localTriangle < 256u);
        dag.emissivePrimitiveMap[primitives[i].primitive] =
            (meshletTriangles[i].meshletOrdinal << 8u) | meshletTriangles[i].localTriangle;
    }
    dagClusters = {}; // No longer needed
}
void FImportedMesh::Optimize()
{
    if (uv1.empty())
        return OptimizeVertexIndex(vertices, lods[0].indices);
    // An authored UV1 seam also participates in the weld key.
    CHECK(uv1.size() == vertices.size());
    struct Vertex
    {
        FVertex v;
        uint32_t secondary;
    };
    Vector<Vertex> joined(vertices.get_allocator().mResource);
    joined.reserve(vertices.size());
    for (size_t i = 0; i < vertices.size(); ++i)
        joined.push_back({vertices[i], uv1[i]});
    OptimizeVertexIndex(joined, lods[0].indices);
    vertices.resize(joined.size());
    uv1.resize(joined.size());
    for (size_t i = 0; i < joined.size(); ++i)
    {
        vertices[i] = joined[i].v;
        uv1[i] = joined[i].secondary;
    }
}

FImportedMesh Asset::CookRigidMesh(Mesh const& source, Allocator* alloc)
{
    FImportedMesh mesh(alloc);
    mesh.vertices.assign(source.vertices.begin(), source.vertices.end());
    mesh.lods.emplace_back(alloc).indices.assign(source.indices.begin(), source.indices.end());
    if (source.lightmapUV.size() == source.vertices.size())
    {
        mesh.uv1.reserve(source.lightmapUV.size());
        for (auto uv : source.lightmapUV)
            mesh.uv1.push_back(glm::packUnorm2x16(uv));
    }
    // The local atlas cook already ran Optimize and split the vertices. Keep those exact IDs.
    if (source.lightmapCharts.empty())
        mesh.Optimize();
    mesh.ClusterizeDAG();
    mesh.Quantize();
    return mesh;
}

Pair<FSerializedMesh, Vector<unsigned char>> Asset::PackMesh(Mesh const& source, Allocator* alloc)
{
    return SerializedFromMesh(CookRigidMesh(source, alloc), alloc);
}
