#pragma once
#include <Core/Container.hpp>
#include <Math/Math.hpp>
#include "GeometryData.h"
#include "MeshTopology.h"
#include "Metadata.hpp"
#include "Precompute.hpp"
#include "Serialization.hpp"
using namespace Foundation;
using namespace Core;
using namespace Math;

constexpr uint32_t kMeshletMaxVertices = 64; // max vertices per meshlet
constexpr uint32_t kMeshletMaxTriangles = 96; // max triangles per meshlet (indices=3*triangles)

FSerializedBounds VertexBounds(Span<const FVertex> vertices);
FPositionFrame PositionFrame(FSerializedBounds const& bounds);

#pragma pack(push,4)
struct FQVertex
{
    int16_t position[4]; // SNORM16 xyz in the mesh position frame, zero w
    uint32_t tbn32; // packed tangent frame
    uint16_t uv[2]; // quantized FP16 [uv]

    static uint32_t PackTBN(const float3& normal, const float3& tangent, float bitangentSign);
    static void UnpackTBN(uint32_t packed, float3& outNormal, float3& outTangent, float& outBitangentSign);

    void PackPosition(float3 p, FPositionFrame const& frame);
    float3 Position(FPositionFrame const& frame) const;
    static FQVertex Pack(FVertex const& vertex, FPositionFrame const& frame);
    static FVertex Unpack(FQVertex const& vertex, FPositionFrame const& frame);
};
static_assert(sizeof(FQVertex) == 16);

// CPU and GPU dynamic meshes always store object-space FP32 positions.
struct FDynamicVertex
{
    float3 position;
    uint32_t tbn32;
    uint16_t uv[2];

    static FDynamicVertex Pack(FVertex const& vertex);
};
static_assert(sizeof(FDynamicVertex) == 20 && offsetof(FDynamicVertex, tbn32) == 12 &&
              offsetof(FDynamicVertex, uv) == 16);
#pragma pack(pop)


// CPU metadata shared by instances. Only probe bakes upload the packed table.
struct FMeshTopology
{
    uint32_t components[4]{};
    uint32_t boundaryEdges{}, nonManifoldEdges{}, windingConflicts{}, degenerateTriangles{};
    Vector<uint32_t> words{GLOBAL_ALLOC};

    uint32_t Count(MeshShell kind) const { return components[uint32_t(kind)]; }
    MeshShell Shell(uint32_t triangle) const
    {
        return MeshShell((words[triangle / 16] >> (2 * (triangle % 16))) & 3);
    }
};
SharedPtr<const FMeshTopology> AnalyzeMeshTopology(Span<const FQVertex> vertices, Span<const uint32_t> indices);

struct FSerializedMeshLOD
{
    FBlobRef indices;
    uint32_t indexCount{0};
};

struct FSerializedMesh
{
    FUUID id{};
    FSerializedBounds bounds;
    FBlobRef vertices;
    FBlobRef uv1; // Optional UNORM16x2, indexed like FQVertex.
    uint32_t vertexCount{0};
    Vector<FSerializedMeshLOD> lods;
    FBlobRef dagGroups;
    FBlobRef dagMeshlets;
    FBlobRef dagMeshletTri;
    FBlobRef dagMeshletVtx;
    FBlobRef emissiveMeshlets;
    FBlobRef emissiveAliases;
    FBlobRef emissivePrimitiveMap;
    SharedPtr<const FMeshTopology> topology;

    explicit FSerializedMesh(Allocator* alloc = GLOBAL_ALLOC)
        : lods(alloc)
    {
    }
};

struct FImportedMesh
{
    Vector<FVertex> vertices; // Full precision, raw vertices. Used by importers.
    FSerializedBounds positionBounds{}; // Retain the exact quantization domain across decode/serialize.
    Vector<FQVertex> verticesQuantized; // Quantized vertex data for GPU upload.
    Vector<uint32_t> uv1; // Optional packed secondary UV channel.
    struct LOD
    {
        Vector<uint32_t> indices; // Full precision triangle indices
        LOD(Allocator* alloc) : indices(alloc) {}
    };
    Vector<LOD> lods;
    struct DAG
    {
        Vector<FLODGroup> groups; // LOD groups with error bounds
        Vector<FMeshlet> meshlets; // Meshlets built from all clusters
        Vector<uint8_t> meshletTri; // Meshlet local triangle indices
        Vector<uint32_t> meshletVtx; // Meshlet vertex indices into vertices/verticesQuantized
        Vector<FEmissiveMeshlet> emissiveMeshlets;
        Vector<GSAlias> emissiveAliases;
        Vector<uint32_t> emissivePrimitiveMap;
        DAG(Allocator* alloc) :
            groups(alloc), meshlets(alloc), meshletTri(alloc), meshletVtx(alloc),
            emissiveMeshlets(alloc), emissiveAliases(alloc), emissivePrimitiveMap(alloc)
        {
        }
    } dag;

    FImportedMesh(Allocator* alloc);
    /**
     * @brief Optimize vertex reuse with meshoptimizer
     */
    void Optimize();
    /**
     * @brief Creates N LOD levels, iteratively scaling down by 'scale' factor
     *        and populates @ref lods index data
     */
    void SimplifyLOD(int levels, float scale);
    /**
     * @brief Partitions the clusters of LOD levels into a DAG
     */
    void ClusterizeDAG();
    /**
     * @brief Quantizes vertex data into more compact representation
     *        Fills @ref quantizedVertices with quantized data from @ref rawVertices
     */
    void Quantize();
    /**
     * @brief Dequantizes quantized vertex back into full precision representation
     *        Fills @ref rawVertices with dequantized data from @ref quantizedVertices
     */
    void Dequantize();
    /**
     * @brief Prepares quantized GPU data buffers from possibly full-precision, or compressed data.
     * @return `true` when quantized and other buffers are available to be uploaded
     */
    bool EnsureQuantized();
    [[nodiscard]] bool IsQuantized() const { return !verticesQuantized.empty(); }
    /**
     * @brief Prepares full-precision data for CPU access
     */
    bool EnsureRaw();
    [[nodiscard]] bool IsRaw() const { return !vertices.empty(); }
    /**
     * @brief Returns a lower bound estimate of the size of the quantized mesh data.
     *        The size is conservative in that it's 100% accurate only when the data is written
     *        sequentially, without alignment requirements.
     * @note This is ONLY valid when @ref EnsureQuantized is true.
     */
    [[nodiscard]] size_t CalculateQuantizedBound(bool lod, bool dag) const;
};

/* -- Math Exports -- */
void CoordinateSystem(float3 n, float3& b1, float3& b2);
float2 PackUnitOctahedralSnorm(float3 v);
float3 UnpackUnitOctahedralSnorm(float2 v);
float PackUnitCircleSnorm(float2 v);
float2 UnpackUnitCircleSnorm(float v);

/**
 * @brief Recomputes smooth per-vertex normals from positions over an indexed triangle list.
 * @details Area-weighted face-normal accumulation, then normalize. Needed after POSITION-only morph
 *          deformation (which moves vertices without supplying normals); run it on the morphed
 *          vertices before packing/skinning so shading matches the deformed surface. Tangents are
 *          left as-is (re-projected onto the new normal frame by @ref FQVertex::PackTBN).
 */
void RecomputeNormals(Span<FVertex> verts, Span<const uint32_t> indices);

Pair<FSerializedMesh, Vector<unsigned char>> SerializedFromMesh(FImportedMesh const& mesh, Allocator* alloc = GLOBAL_ALLOC);
