#include <Math/Quantize.hpp>
#include "Mesh.hpp"
#include <algorithm>
#include <cmath>

// -- quantize
constexpr float EPS = 1e-6;
// Building an Orthonormal Basis from a 3D Unit Vector Without Normalization - Frisvad, 2012
// https://backend.orbit.dtu.dk/ws/portalfiles/portal/126824972/onb_frisvad_jgt2012_v2.pdf
void CoordinateSystem(float3 n, float3& b1, float3& b2)
{
    if (n.z < -0.9999999)
    {
        b1 = float3(0.0, -1.0, 0.0);
        b2 = float3(-1.0, 0.0, 0.0);
        return;
    }
    float a = 1.0 / (1.0 + n.z);
    float b = -n.x * n.y * a;
    b1 = float3(1.0 - n.x * n.x * a, b, -n.x);
    b2 = float3(b, 1.0 - n.y * n.y * a, -n.y);
}
// Original formulation from: https://jcgt.org/published/0003/02/01/paper.pdf
// R3, L2 to L1 projection on unit sphere
float2 PackUnitOctahedralSnorm(float3 v)
{
    v /= float3(fabsf(v.x) + fabsf(v.y) + fabsf(v.z));
    return v.z >= EPS ? v.xy() : (float2(1.0f) - abs(float2(v.yx()))) * sign(float2(v.xy() + EPS));
}
// Original formulation from: https://jcgt.org/published/0003/02/01/paper.pdf
// R3, L1 to L2 projection on unit sphere
float3 UnpackUnitOctahedralSnorm(float2 v)
{
    float3 nor = float3(v.xy(), 1.0f - fabsf(v.x) - fabsf(v.y));
    float2 xy = nor.z >= EPS ? v.xy() : (float2(1.0f) - abs(float2(v.yx()))) * sign(float2(v.xy() + EPS));
    return normalize(float3(xy.x, xy.y, nor.z));
}
// R2, L2 to L1 projection on unit circle
float PackUnitCircleSnorm(float2 v){
    v /= fabsf(v.x) + fabsf(v.y);
    return v.y >= EPS ? (v.x + 1.0f) * 0.5f : -(v.x + 1.0f) * 0.5f;
}
// R2, L1 to L2 projection on unit circle
float2 UnpackUnitCircleSnorm(float v){
    float x = fabsf(v) * 2.0f - 1.0f;
    float y = 1.0f - fabsf(x);
    return normalize(v >= 0.0f ? float2(x, y) : float2(x, -y));
}

void RecomputeNormals(Span<FVertex> verts, Span<const uint32_t> indices)
{
    for (FVertex& v : verts)
        v.normal = float3(0.0f);
    for (size_t i = 0; i + 2 < indices.size(); i += 3)
    {
        uint32_t a = indices[i], b = indices[i + 1], c = indices[i + 2];
        if (a >= verts.size() || b >= verts.size() || c >= verts.size())
            continue;
        // Area-weighted face normal (unnormalized cross) accumulated onto each vertex.
        float3 fn = cross(verts[b].position - verts[a].position, verts[c].position - verts[a].position);
        verts[a].normal += fn;
        verts[b].normal += fn;
        verts[c].normal += fn;
    }
    for (FVertex& v : verts)
    {
        float len = length(v.normal);
        v.normal = len > 1e-12f ? v.normal / len : float3(0.0f, 1.0f, 0.0f);
    }
}
// Compact TBN frame packing
// Tangent is derived from orthonormal basis around normal with a rotation angle
// Similar to 3 BYTE TANGENT FRAMES from "Rendering the Hellscape of Doom Eternal - SIGGRAPH 2020" by Jorge Jimenez et
// al.
// Octahedral normal [12+12] + tangent rotation [7] + bitangent sign [1]
uint32_t FQVertex::PackTBN(const float3& normal, const float3& tangent, float bitangentSign)
{
    float3 b1, b2;
    CoordinateSystem(normal, b1, b2);
    float cosAngle = dot(tangent, b1), sinAngle = dot(tangent, b2);
    float octAngle = PackUnitCircleSnorm(float2(cosAngle, sinAngle));
    float2 oct = PackUnitOctahedralSnorm(normal);
    uint32_t nX = quantizeSnormShifted(oct.x, 12), nY = quantizeSnormShifted(oct.y, 12);
    uint32_t tA = quantizeSnormShifted(octAngle, 7);
    uint32_t bS = bitangentSign >= 0.0f ? 1 : 0;
    uint32_t tbn32 = 0;
    tbn32 = bitfieldInsert(tbn32, nX, 0, 12);
    tbn32 = bitfieldInsert(tbn32, nY, 12, 12);
    tbn32 = bitfieldInsert(tbn32, tA, 24, 7);
    tbn32 = bitfieldInsert(tbn32, bS, 31, 1);
    return tbn32;
}
void FQVertex::UnpackTBN(uint32_t packed, float3& outNormal, float3& outTangent, float& outBitangentSign)
{
    uint32_t nX = bitfieldExtract(packed, 0, 12);
    uint32_t nY = bitfieldExtract(packed, 12, 12);
    uint32_t tA = bitfieldExtract(packed, 24, 7);
    uint32_t bS = bitfieldExtract(packed, 31, 1);
    float2 normalOct = float2(dequantizeSnormShifted(nX, 12), dequantizeSnormShifted(nY, 12));
    outNormal = UnpackUnitOctahedralSnorm(normalOct);
    float octAngle = dequantizeSnormShifted(tA, 7);
    float2 octXY = UnpackUnitCircleSnorm(octAngle);
    float3 b1, b2;
    CoordinateSystem(outNormal, b1, b2);
    outTangent = octXY.x * b1 + octXY.y * b2;
    outBitangentSign = bS == 1 ? 1.0f : -1.0f;
}
FSerializedBounds VertexBounds(Span<const FVertex> vertices)
{
    auto bounds = FSerializedBounds::Empty();
    for (auto const& vertex : vertices)
        bounds += vertex.position;
    return bounds;
}

FPositionFrame PositionFrame(FSerializedBounds const& bounds)
{
    CHECK(bounds.IsValid());
    float3 center = bounds.min * .5f + bounds.max * .5f;
    // Keep the BLAS transform invertible for planar meshes. Constant axes encode as zero.
    float3 extent = max(max(bounds.max - center, center - bounds.min), float3(1e-8f));
    return {{extent.x, 0, 0, center.x}, {0, extent.y, 0, center.y}, {0, 0, extent.z, center.z}};
}

void FQVertex::PackPosition(float3 p, FPositionFrame const& frame)
{
    float3 q = round(clamp((p - frame.Center()) / frame.Extent(), -1.f, 1.f) * 32767.f);
    for (int i = 0; i < 3; ++i)
        position[i] = static_cast<int16_t>(q[i]);
    position[3] = 0;
}

float3 FQVertex::Position(FPositionFrame const& frame) const
{
    float3 q(position[0], position[1], position[2]);
    return (q / 32767.f) * frame.Extent() + frame.Center();
}

FDynamicVertex FDynamicVertex::Pack(FVertex const& vertex)
{
    return {vertex.position, FQVertex::PackTBN(vertex.normal, vertex.tangent, vertex.bitangentSign),
            {quantizeFP16(vertex.uv[0]), quantizeFP16(vertex.uv[1])}};
}

FQVertex FQVertex::Pack(FVertex const& vertex, FPositionFrame const& frame)
{
    auto v = FDynamicVertex::Pack(vertex);
    FQVertex result{{}, v.tbn32, {v.uv[0], v.uv[1]}};
    result.PackPosition(vertex.position, frame);
    return result;
}

FVertex FQVertex::Unpack(FQVertex const& vertex, FPositionFrame const& frame)
{
    FVertex result;
    result.position = vertex.Position(frame);
    UnpackTBN(vertex.tbn32, result.normal, result.tangent, result.bitangentSign);
    result.uv[0] = dequantizeFP16(vertex.uv[0]);
    result.uv[1] = dequantizeFP16(vertex.uv[1]);
    return result;
}

SharedPtr<const FMeshTopology> AnalyzeMeshTopology(Span<const FQVertex> vertices, Span<const uint32_t> indices)
{
    CHECK(indices.size() % 3 == 0);
    auto result = ConstructShared<FMeshTopology>(GLOBAL_ALLOC);
    const uint32_t count = uint32_t(indices.size() / 3);
    result->words.resize((count + 15) / 16);
    // Weld in the same position domain as the BLAS. UV seams and split normals
    // do not create holes. The positive diagonal decode preserves volume sign.
    Vector<uint32_t> weld(GLOBAL_ALLOC);
    weld.reserve(vertices.size());
    {
        HashMap<uint64_t, uint32_t> positions(GLOBAL_ALLOC);
        positions.reserve(vertices.size());
        for (auto const& vertex : vertices)
        {
            auto p = vertex.position;
            uint64_t key = uint16_t(p[0]) | (uint64_t(uint16_t(p[1])) << 16) | (uint64_t(uint16_t(p[2])) << 32);
            weld.push_back(positions.try_emplace(key, uint32_t(weld.size())).first->second);
        }
    }
    struct Component
    {
        uint32_t parent;
        bool open{}, ambiguous{};
        double volume{};
    };
    struct Edge
    {
        uint32_t lo, hi, triangle;
        bool reverse;
    };
    Vector<Component> parts(GLOBAL_ALLOC);
    Vector<Edge> edges(GLOBAL_ALLOC);
    parts.reserve(count);
    edges.reserve(indices.size());
    auto point = [&](uint32_t i) {
        auto p = vertices[i].position;
        return glm::dvec3(p[0], p[1], p[2]);
    };
    for (uint32_t t = 0; t < count; ++t)
    {
        uint32_t v[3];
        for (uint32_t j = 0; j < 3; ++j)
        {
            CHECK(indices[t * 3 + j] < weld.size());
            v[j] = weld[indices[t * 3 + j]];
        }
        auto a = point(v[0]), b = point(v[1]), c = point(v[2]);
        auto normal = glm::cross(b - a, c - a);
        auto& part = parts.emplace_back(Component{t});
        if (normal == glm::dvec3(0))
        {
            part.ambiguous = true;
            ++result->degenerateTriangles;
            continue; // A collapsed face must not join otherwise separate shells.
        }
        part.volume = glm::dot(a, normal);
        for (uint32_t j = 0; j < 3; ++j)
        {
            uint32_t x = v[j], y = v[(j + 1) % 3];
            edges.push_back({std::min(x, y), std::max(x, y), t, x > y});
        }
    }
    std::sort(edges.begin(), edges.end(), [](Edge a, Edge b) {
        return a.lo != b.lo ? a.lo < b.lo : a.hi < b.hi;
    });
    auto root = [&](uint32_t t) {
        while (parts[t].parent != t)
            t = parts[t].parent = parts[parts[t].parent].parent;
        return t;
    };
    for (size_t i = 0; i < edges.size();)
    {
        auto first = edges[i];
        size_t end = i + 1;
        uint32_t owner = root(first.triangle);
        while (end < edges.size() && edges[end].lo == first.lo && edges[end].hi == first.hi)
        {
            uint32_t other = root(edges[end++].triangle);
            if (owner == other) continue;
            if (other < owner) std::swap(owner, other);
            parts[other].parent = owner;
            parts[owner].open |= parts[other].open;
            parts[owner].ambiguous |= parts[other].ambiguous;
            parts[owner].volume += parts[other].volume;
        }
        if (end == i + 1)
        {
            ++result->boundaryEdges;
            parts[owner].open = true;
        }
        else if (end > i + 2 || first.reverse == edges[i + 1].reverse)
        {
            if (end > i + 2) ++result->nonManifoldEdges;
            else ++result->windingConflicts;
            parts[owner].ambiguous = true;
        }
        i = end;
    }
    for (uint32_t t = 0; t < count; ++t)
    {
        auto const& part = parts[root(t)];
        auto kind = part.ambiguous || (!part.open && part.volume == 0) ? MeshShell::Ambiguous :
                    part.open ? MeshShell::Open : part.volume < 0 ? MeshShell::Inverted : MeshShell::Closed;
        if (part.parent == t) ++result->components[uint32_t(kind)];
        result->words[t / 16] |= uint32_t(kind) << (2 * (t % 16));
    }
    return result;
}

Pair<FSerializedMesh, Vector<unsigned char>> SerializedFromMesh(FImportedMesh const& mesh, Allocator* alloc)
{
    CHECK_MSG(mesh.IsQuantized(), "Mesh input is not quantized");

    FSerializedMesh desc(alloc);
    desc.bounds = mesh.positionBounds;
    desc.vertexCount = static_cast<uint32_t>(mesh.verticesQuantized.size());
    if (!mesh.lods.empty())
        desc.topology = AnalyzeMeshTopology(mesh.verticesQuantized, mesh.lods.front().indices);

    Vector<unsigned char> payload(alloc);
    MemoryBlobSerializer serializer(payload);

    desc.vertices = serializer.AppendArray(mesh.verticesQuantized);
    if (!mesh.uv1.empty())
    {
        CHECK(mesh.uv1.size() == desc.vertexCount);
        desc.uv1 = serializer.AppendArray(mesh.uv1);
    }

    desc.lods.reserve(mesh.lods.size());
    for (auto const& lod : mesh.lods)
    {
        FSerializedMeshLOD& lodDesc = desc.lods.emplace_back();
        lodDesc.indexCount = static_cast<uint32_t>(lod.indices.size());
        lodDesc.indices = serializer.AppendArray(lod.indices);
    }

    desc.dagGroups = serializer.AppendArray(mesh.dag.groups);
    desc.dagMeshlets = serializer.AppendArray(mesh.dag.meshlets);
    desc.dagMeshletTri = serializer.AppendArray(mesh.dag.meshletTri);
    desc.dagMeshletVtx = serializer.AppendArray(mesh.dag.meshletVtx);
    desc.emissiveMeshlets = serializer.AppendArray(mesh.dag.emissiveMeshlets);
    desc.emissiveAliases = serializer.AppendArray(mesh.dag.emissiveAliases);
    desc.emissivePrimitiveMap = serializer.AppendArray(mesh.dag.emissivePrimitiveMap);

    return {std::move(desc), std::move(payload)};
}

FImportedMesh::FImportedMesh(Allocator* alloc) :
    vertices(alloc), verticesQuantized(alloc), uv1(alloc), lods(alloc), dag(alloc)
{
}

void FImportedMesh::Quantize()
{
    verticesQuantized.resize(vertices.size());
    positionBounds = VertexBounds(vertices);
    if (vertices.empty())
        return;
    auto frame = PositionFrame(positionBounds);
    for (size_t i = 0; i < vertices.size(); i++)
        verticesQuantized[i] = FQVertex::Pack(vertices[i], frame);
}
void FImportedMesh::Dequantize()
{
    vertices.resize(verticesQuantized.size());
    if (vertices.empty())
        return;
    auto frame = PositionFrame(positionBounds);
    for (size_t i = 0; i < verticesQuantized.size(); i++)
        vertices[i] = FQVertex::Unpack(verticesQuantized[i], frame);
}
// -- optimize
size_t FImportedMesh::CalculateQuantizedBound(bool incLod, bool incDag) const
{
    size_t size = verticesQuantized.size() * sizeof(FQVertex) + uv1.size() * sizeof(uint32_t);
    if (incLod)
        for (auto const& lod : lods)
            size += lod.indices.size() * sizeof(uint32_t);
    if (incDag)
    {
        size += dag.groups.size() * sizeof(FLODGroup);
        size += dag.meshlets.size() * sizeof(FMeshlet);
        size += dag.meshletVtx.size() * sizeof(uint32_t);
        size += dag.meshletTri.size() * sizeof(uint8_t);
    }
    return size;
}
bool FImportedMesh::EnsureQuantized()
{
    if (!verticesQuantized.empty())
        return true;
    // Not quantized. Calculate from full precision data available
    if (!vertices.empty())
    {
        Quantize();
        return true;
    }
    return false;
}
bool FImportedMesh::EnsureRaw()
{
    if (!vertices.empty())
        return true;
    // Not decoded. But has quantized data.
    if (!verticesQuantized.empty())
    {
        Dequantize();
        return true;
    }
    return false;
}
