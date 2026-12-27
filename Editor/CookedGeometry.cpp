#include "CookedGeometry.hpp"
#include <Math/Quantize.hpp>
#include <glm/gtc/packing.hpp>
#include <Asset/Importer/Curve.hpp>
#include <Asset/Importer/Mesh.hpp>
#include <Asset/Lightmap.hpp>

namespace Editor
{
    namespace
    {
        enum Streams : uint32_t
        {
            rigidStream = 1,
            skinStream = 2,
            curveStream = 4,
            uv1Stream = 8,
            morphStream = 16
        };

        template <class A, class M>
        void SkinFields(A& a, M& mesh)
        {
            a.array(mesh.vertices);
            a.array(mesh.indices);
            a.array(mesh.joints);
            a.array(mesh.weights);
        }

        template <class A>
        void RigidFields(A& a, FImportedMesh& mesh)
        {
            auto& dag = mesh.dag;
            a.array(mesh.verticesQuantized);
            a.array(mesh.lods.front().indices);
            a.array(dag.groups);
            a.array(dag.meshlets);
            a.array(dag.meshletVtx);
            a.array(dag.meshletTri);
            a.array(dag.emissiveMeshlets);
            a.array(dag.emissiveAliases);
            a.array(dag.emissivePrimitiveMap);
            auto topology = AnalyzeMeshTopology(mesh.verticesQuantized, mesh.lods.front().indices);
            a(topology->components, topology->boundaryEdges, topology->nonManifoldEdges,
              topology->windingConflicts, topology->degenerateTriangles);
            a.array(topology->words);
            if (!mesh.uv1.empty())
                a.array(mesh.uv1);
        }

        FBlobRef Blob(AssetBytes const& data, const uint8_t* base, uint32_t stride)
        {
            return {.offset = size_t(data.data() - base), .storedSize = data.size(), .decodedSize = data.size(),
                    .count = uint32_t(data.size() / stride), .stride = stride};
        }
        // Cooked scenes can be supplied independently of the Library. Their streams can start
        // at an unaligned file offset, including arrays of uint32_t and float4.
        template <class T>
        T PackedValue(const uint8_t* bytes, size_t i)
        {
            T value;
            std::memcpy(&value, bytes + i * sizeof(T), sizeof(T));
            return value;
        }

        bool ValidRigidStreams(CookedGeometry const& g)
        {
            auto const& mesh = g.mesh;
            auto read = [&]<class T>(FBlobRef const& ref, uint32_t i) {
                return PackedValue<T>(g.backing.data() + ref.offset, i);
            };
            auto index = [&](FBlobRef const& ref, uint32_t i) { return read.operator()<uint32_t>(ref, i); };
            auto meshlet = [&](uint32_t i) { return read.operator()<FMeshlet>(mesh.dagMeshlets, i); };
            auto emitter = [&](uint32_t i) { return read.operator()<FEmissiveMeshlet>(mesh.emissiveMeshlets, i); };
            for (auto const& ref : {mesh.lods.front().indices, mesh.dagMeshletVtx})
                for (uint32_t i = 0; i < ref.count; ++i)
                    if (index(ref, i) >= mesh.vertexCount)
                        return false;
            for (uint32_t i = 0; i < mesh.dagMeshlets.count; ++i)
            {
                auto m = meshlet(i);
                if (m.group >= mesh.dagGroups.count || (m.refined != UINT32_MAX && m.refined >= mesh.dagGroups.count) ||
                    !m.vtxCount || m.vtxCount > kMeshletMaxVertices || !m.triCount || m.triCount > kMeshletMaxTriangles ||
                    uint64_t(m.vtxOffset) + m.vtxCount > mesh.dagMeshletVtx.count ||
                    uint64_t(m.triOffset) + 3 * m.triCount > mesh.dagMeshletTri.count)
                    return false;
                auto triangles = g.backing.data() + mesh.dagMeshletTri.offset + m.triOffset;
                for (uint32_t t = 0; t < 3 * m.triCount; ++t)
                    if (triangles[t] >= m.vtxCount)
                        return false;
            }
            uint64_t aliases = 0;
            for (uint32_t i = 0; i < mesh.emissiveMeshlets.count; ++i)
            {
                auto e = emitter(i);
                if (e.meshletIndex >= mesh.dagMeshlets.count || e.triCount != meshlet(e.meshletIndex).triCount ||
                    e.aliasOffset != aliases || aliases + e.triCount > mesh.emissiveAliases.count)
                    return false;
                for (uint32_t t = 0; t < e.triCount; ++t)
                    if (read.operator()<GSAlias>(mesh.emissiveAliases, e.aliasOffset + t).alias >= e.triCount)
                        return false;
                aliases += e.triCount;
            }
            for (uint32_t i = 0; i < mesh.emissivePrimitiveMap.count; ++i)
            {
                auto entry = index(mesh.emissivePrimitiveMap, i);
                if ((entry >> 8) >= mesh.emissiveMeshlets.count || (entry & 255) >= emitter(entry >> 8).triCount)
                    return false;
            }
            return aliases == mesh.emissiveAliases.count;
        }

        void DecodeVertices(Span<const uint8_t> bytes, Span<FVertex> out, FPositionFrame const& frame)
        {
            for (auto& vertex : out)
            {
                FQVertex q;
                std::memcpy(&q, bytes.data(), sizeof(q));
                vertex = FQVertex::Unpack(q, frame);
                bytes = bytes.subspan(sizeof(q));
            }
        }
    } // namespace

    bool WriteCookedGeometry(DocumentIO::Writer& a, Asset::Mesh const& source, MeshUsage usage)
    {
        if (source.curve)
        {
            CookedGeometry g;
            if (usage.skinned || usage.lightmap || !Asset::PackCurve(*source.curve, g.curve, g.bytes))
                return false;
            a(uint32_t(curveStream), g.curve.bounds);
            a.array(source.curve->leaves);
            a.raw(g.bytes.data() + g.curve.vertices.offset, g.curve.vertices.storedSize);
            a.raw(g.bytes.data() + g.curve.indices.offset, g.curve.indices.storedSize);
            return true;
        }
        uint32_t streams = usage.rigid ? rigidStream : 0;
        if (usage.skinned)
            streams |= skinStream;
        if (!source.targets.empty())
        {
            if (streams != skinStream)
                return false;
            streams |= morphStream;
        }
        if (usage.lightmap && !usage.rigid)
            return false;
        if (!streams || source.indices.empty() || source.indices.size() % 3 ||
            std::ranges::any_of(std::as_const(source.indices), [&](uint32_t i) { return i >= source.vertices.size(); }))
            return false;
        Asset::Mesh unwrapped;
        Asset::Mesh const* rigidSource = &source;
        if (usage.lightmap)
        {
            unwrapped = source;
            String diagnostic;
            if (!Asset::CookLightmapMesh(unwrapped, diagnostic))
                return false;
            rigidSource = &unwrapped;
        }
        if (usage.rigid && !rigidSource->lightmapUV.empty())
        {
            if (rigidSource->lightmapUV.size() != rigidSource->vertices.size())
                return false;
            streams |= uv1Stream;
        }
        a(streams);
        if (streams & skinStream)
            SkinFields(a, source);
        if (streams & morphStream)
            DocumentIO::MorphFields(a, source);
        if (usage.rigid)
        {
            auto mesh = Asset::CookRigidMesh(*rigidSource);
            if (!mesh.positionBounds.IsValid())
                return false;
            a(mesh.positionBounds);
            RigidFields(a, mesh);
        }
        return true;
    }

    bool ReadCookedGeometry(DocumentIO::Reader& r, Asset::Mesh& source, SharedPtr<const CookedGeometry>& geometry,
                            bool trustedLibrary)
    {
        if (!r.backing)
        {
            auto storage = AssetBytes::FromOwned(r.bytes);
            DocumentIO::Reader reader{storage.Bytes(), r.ok, r.description, std::move(storage)};
            bool result = ReadCookedGeometry(reader, source, geometry, trustedLibrary);
            r.bytes = r.bytes.last(reader.bytes.size());
            r.ok = reader.ok;
            return result;
        }
        uint32_t streams{};
        r(streams);
        if (streams == curveStream)
        {
            auto curve = ConstructShared<Asset::Curve>(GLOBAL_ALLOC);
            r(curve->bounds);
            auto start = r.bytes;
            auto leaves = r.arrayBytes<FCurveLeaf>();
            size_t count = leaves.size() / sizeof(FCurveLeaf);
            if (!r.ok || !curve->bounds.IsValid() || !count || count > UINT32_MAX / 12) return false;
            auto vertices = r.take(count * 8 * sizeof(FCurveDOTSVertex));
            auto indices = r.take(count * 12 * sizeof(uint32_t));
            if (!r.ok) return false;
            if (!trustedLibrary)
                for (size_t i = 0; i < count * 12; ++i)
                    if (PackedValue<uint32_t>(indices.data(), i) / 8 != i / 12)
                        return false;
            auto g = ConstructShared<CookedGeometry>(GLOBAL_ALLOC);
            g->backing = r.backing.Slice(size_t(start.data() - r.backing.data()), start.size() - r.bytes.size());
            g->curve.bounds = curve->bounds;
            g->curve.vertices = Blob(vertices, start.data(), sizeof(FCurveDOTSVertex));
            g->curve.indices = Blob(indices, start.data(), sizeof(uint32_t));
            g->curve.leaves = Blob(leaves, start.data(), sizeof(FCurveLeaf));
            curve->leaves.Borrow(std::move(leaves));
            source.curve = std::move(curve);
            geometry = std::move(g);
            return true;
        }
        if (!streams || (streams & ~(rigidStream | skinStream | uv1Stream | morphStream)) ||
            ((streams & morphStream) && streams != (skinStream | morphStream)) ||
            ((streams & uv1Stream) && !(streams & rigidStream)))
            return false;
        if (streams & skinStream)
        {
            SkinFields(r, source);
            if (streams & morphStream)
                DocumentIO::MorphFields(r, source);
            bool hasSkin = !(streams & morphStream) || !source.joints.empty() || !source.weights.empty();
            if (!r.ok || source.indices.empty() || source.indices.size() % 3 ||
                (hasSkin && (source.joints.size() != source.vertices.size() || source.weights.size() != source.vertices.size())) ||
                std::ranges::any_of(std::as_const(source.indices), [&](uint32_t i) { return i >= source.vertices.size(); }))
                return false;
        }
        if (streams & rigidStream)
        {
            FSerializedBounds bounds;
            r(bounds);
            auto start = r.bytes;
            auto vertices = r.arrayBytes<FQVertex>();
            auto indices = r.arrayBytes<uint32_t>();
            if (!r.ok || !bounds.IsValid() || vertices.empty() || indices.empty() || indices.size() % 12) return false;
            auto g = ConstructShared<CookedGeometry>(GLOBAL_ALLOC);
            auto& m = g->mesh;
            m.bounds = bounds;
            m.vertices = Blob(vertices, start.data(), sizeof(FQVertex));
            m.vertexCount = m.vertices.count;
            auto& lod = m.lods.emplace_back();
            lod.indices = Blob(indices, start.data(), sizeof(uint32_t));
            lod.indexCount = lod.indices.count;
            auto read = [&]<class T>(FBlobRef& ref) {
                auto data = r.arrayBytes<T>();
                if (r.ok) ref = Blob(data, start.data(), sizeof(T));
            };
            read.operator()<FLODGroup>(m.dagGroups);
            read.operator()<FMeshlet>(m.dagMeshlets);
            read.operator()<uint32_t>(m.dagMeshletVtx);
            read.operator()<uint8_t>(m.dagMeshletTri);
            read.operator()<FEmissiveMeshlet>(m.emissiveMeshlets);
            read.operator()<GSAlias>(m.emissiveAliases);
            read.operator()<uint32_t>(m.emissivePrimitiveMap);
            auto topology = ConstructShared<FMeshTopology>(GLOBAL_ALLOC);
            r(topology->components, topology->boundaryEdges, topology->nonManifoldEdges,
              topology->windingConflicts, topology->degenerateTriangles);
            r.array(topology->words);
            if (!r.ok || topology->words.size() != (lod.indexCount / 3 + 15) / 16) return false;
            m.topology = std::move(topology);
            if (streams & uv1Stream)
            {
                auto uv = r.arrayBytes<uint32_t>();
                if (!r.ok || uv.size() != size_t(m.vertexCount) * sizeof(uint32_t))
                    return false;
                m.uv1 = Blob(uv, start.data(), sizeof(uint32_t));
                if (!(streams & skinStream))
                    source.lightmapUV.DecodeOnRead(std::move(uv), m.vertexCount, [](Span<const uint8_t> src, Span<float2> dst)
                    {
                        for (size_t i = 0; i < dst.size(); ++i)
                            dst[i] = glm::unpackUnorm2x16(PackedValue<uint32_t>(src.data(), i));
                    });
            }
            if (!r.ok || !m.dagMeshlets.count || m.emissivePrimitiveMap.count != lod.indexCount / 3) return false;
            g->backing = r.backing.Slice(size_t(start.data() - r.backing.data()), start.size() - r.bytes.size());
            if (!trustedLibrary && !ValidRigidStreams(*g))
                return false;
            if (!(streams & skinStream))
            {
                source.vertices.DecodeOnRead(std::move(vertices), m.vertexCount,
                    [frame = PositionFrame(bounds)](Span<const uint8_t> bytes, Span<FVertex> out)
                    { DecodeVertices(bytes, out, frame); });
                source.indices.Borrow(std::move(indices));
            }
            geometry = std::move(g);
        }
        return true;
    }
} // namespace Editor
