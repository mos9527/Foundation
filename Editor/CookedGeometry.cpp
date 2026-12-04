#include "CookedGeometry.hpp"
#include <Asset/Importer/Curve.hpp>
#include <Asset/Importer/Mesh.hpp>

namespace Editor
{
    namespace
    {
        enum Streams : uint32_t
        {
            rigidStream = 1,
            skinStream = 2,
            curveStream = 4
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
        }

        bool ValidRigidMesh(FImportedMesh const& mesh)
        {
            auto const& d = mesh.dag;
            size_t vertices = mesh.verticesQuantized.size();
            auto const& indices = mesh.lods.front().indices;
            auto invalidIndex = [vertices](uint32_t i) { return i >= vertices; };
            if (!vertices || indices.empty() || indices.size() % 3 || d.meshlets.empty() ||
                std::ranges::any_of(indices, invalidIndex) || std::ranges::any_of(d.meshletVtx, invalidIndex))
                return false;
            for (auto& m : d.meshlets)
            {
                if (m.group >= d.groups.size() || (m.refined != UINT32_MAX && m.refined >= d.groups.size()) ||
                    !m.vtxCount || m.vtxCount > kMeshletMaxVertices || !m.triCount ||
                    m.triCount > kMeshletMaxTriangles || uint64_t(m.vtxOffset) + m.vtxCount > d.meshletVtx.size() ||
                    uint64_t(m.triOffset) + 3 * m.triCount > d.meshletTri.size())
                    return false;
                for (uint32_t t = 0; t < 3 * m.triCount; ++t)
                    if (d.meshletTri[m.triOffset + t] >= m.vtxCount)
                        return false;
            }
            size_t aliases = 0;
            for (auto& e : d.emissiveMeshlets)
            {
                if (e.meshletIndex >= d.meshlets.size() || e.triCount != d.meshlets[e.meshletIndex].triCount ||
                    e.aliasOffset != aliases || aliases + e.triCount > d.emissiveAliases.size())
                    return false;
                for (uint32_t t = 0; t < e.triCount; ++t)
                    if (d.emissiveAliases[aliases + t].alias >= e.triCount)
                        return false;
                aliases += e.triCount;
            }
            if (aliases != d.emissiveAliases.size() || d.emissivePrimitiveMap.size() != indices.size() / 3)
                return false;
            for (auto entry : d.emissivePrimitiveMap)
                if ((entry >> 8) >= d.emissiveMeshlets.size() ||
                    (entry & 255) >= d.emissiveMeshlets[entry >> 8].triCount)
                    return false;
            return true;
        }
    } // namespace

    bool WriteCookedGeometry(DocumentIO::Writer& a, Asset::Mesh const& source, MeshUsage usage)
    {
        if (source.curve)
        {
            CookedGeometry g;
            if (usage.skinned || !Asset::PackCurve(*source.curve, g.curve, g.bytes))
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
        if (!streams || source.indices.empty() || source.indices.size() % 3 ||
            std::ranges::any_of(source.indices, [&](uint32_t i) { return i >= source.vertices.size(); }))
            return false;
        a(streams);
        if (streams & skinStream)
            SkinFields(a, source);
        if (usage.rigid)
        {
            auto mesh = Asset::CookRigidMesh(source);
            RigidFields(a, mesh);
        }
        return true;
    }

    bool ReadCookedGeometry(DocumentIO::Reader& r, Asset::Mesh& source, SharedPtr<const CookedGeometry>& geometry)
    {
        uint32_t streams{};
        r(streams);
        if (streams == curveStream)
        {
            auto curve = std::make_shared<Asset::Curve>();
            r(curve->bounds);
            r.array(curve->leaves);
            size_t count = curve->leaves.size();
            size_t perLeaf = 8 * sizeof(FCurveDOTSVertex) + 12 * sizeof(uint32_t);
            if (!r.ok || !curve->bounds.IsValid() || !count || count > UINT32_MAX / (perLeaf + sizeof(FCurveLeaf)) ||
                count > r.bytes.size() / perLeaf)
                return false;
            auto g = std::make_shared<CookedGeometry>();
            MemoryBlobSerializer blobs(g->bytes);
            auto& c = g->curve;
            c.bounds = curve->bounds;
            c.vertices = blobs.AppendBytes(r.bytes.data(), count * 8 * sizeof(FCurveDOTSVertex), uint32_t(count * 8),
                                           sizeof(FCurveDOTSVertex));
            r.bytes = r.bytes.subspan(c.vertices.storedSize);
            Vector<uint32_t> indices(count * 12, 0, GLOBAL_ALLOC);
            r.raw(indices.data(), indices.size() * sizeof(uint32_t));
            for (size_t i = 0; i < indices.size(); ++i)
                if (indices[i] / 8 != i / 12)
                    return false;
            c.indices = blobs.AppendArray(indices);
            c.leaves = blobs.AppendArray(curve->leaves);
            source.curve = std::move(curve);
            geometry = std::move(g);
            return true;
        }
        if (!streams || (streams & ~(rigidStream | skinStream)))
            return false;
        if (streams & skinStream)
        {
            SkinFields(r, source);
            if (!r.ok || source.indices.empty() || source.indices.size() % 3 ||
                source.joints.size() != source.vertices.size() || source.weights.size() != source.vertices.size() ||
                std::ranges::any_of(source.indices, [&](uint32_t i) { return i >= source.vertices.size(); }))
                return false;
        }
        if (streams & rigidStream)
        {
            FImportedMesh mesh(GLOBAL_ALLOC);
            mesh.lods.emplace_back(GLOBAL_ALLOC);
            RigidFields(r, mesh);
            if (!r.ok || !ValidRigidMesh(mesh))
                return false;
            mesh.Dequantize();
            auto [desc, bytes] = SerializedFromMesh(mesh);
            auto g = std::make_shared<CookedGeometry>();
            g->mesh = std::move(desc);
            g->bytes = std::move(bytes);
            geometry = std::move(g);
            if (!(streams & skinStream))
            {
                source.vertices = std::move(mesh.vertices);
                source.indices = std::move(mesh.lods.front().indices);
            }
        }
        return true;
    }
} // namespace Editor
