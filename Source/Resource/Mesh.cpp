#include <Math/Quantize.hpp>
#include "Mesh.hpp"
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

Pair<FSerializedMesh, Vector<unsigned char>> SerializedFromMesh(FImportedMesh const& mesh, Allocator* alloc)
{
    CHECK_MSG(mesh.IsQuantized(), "Mesh input is not quantized");

    FSerializedMesh desc(alloc);
    desc.bounds = mesh.positionBounds;
    desc.vertexCount = static_cast<uint32_t>(mesh.verticesQuantized.size());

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
