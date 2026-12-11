#include "Curve.hpp"
#include <Math/Quantize.hpp>
namespace Asset
{
    bool PackCurve(Curve const& curve, FSerializedCurve& data, Vector<unsigned char>& payload)
    {
        auto const& leaves = curve.leaves;
        size_t const bytesPerLeaf = 8 * sizeof(FCurveDOTSVertex) + 12 * sizeof(uint32_t) + sizeof(FCurveLeaf);
        if (leaves.empty() || leaves.size() > UINT32_MAX / bytesPerLeaf)
            return false;
        Vector<FCurveDOTSVertex> vertices(GLOBAL_ALLOC);
        Vector<uint32_t> indices(GLOBAL_ALLOC);
        vertices.reserve(8 * leaves.size());
        indices.reserve(12 * leaves.size());
        auto pack = [](float3 p)
        { return FCurveDOTSVertex{{quantizeFP16(p.x), quantizeFP16(p.y), quantizeFP16(p.z), 0}}; };
        // Two orthogonal quads per leaf. The shaders recover the leaf from vertexID / 8 or primitiveID / 4.
        constexpr float radiusScale = 1.1107207345f; // (pi/4) / sin(pi/4) for volume-compensated DOTS
        for (auto const& leaf : leaves)
        {
            float3 s, t;
            CoordinateSystem(normalize(leaf.p1 - leaf.p0), s, t);
            for (auto side : {s, t})
            {
                auto base = uint32_t(vertices.size());
                vertices.push_back(pack(leaf.p0 + side * (leaf.r0 * radiusScale)));
                vertices.push_back(pack(leaf.p1 + side * (leaf.r1 * radiusScale)));
                vertices.push_back(pack(leaf.p1 - side * (leaf.r1 * radiusScale)));
                vertices.push_back(pack(leaf.p0 - side * (leaf.r0 * radiusScale)));
                indices.insert(indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
            }
        }
        payload.reserve(leaves.size() * bytesPerLeaf);
        MemoryBlobSerializer serializer(payload);
        data = {.bounds = curve.bounds,
                .vertices = serializer.AppendArray(vertices),
                .indices = serializer.AppendArray(indices),
                .leaves = serializer.AppendBytes(leaves.data(), leaves.size() * sizeof(FCurveLeaf), uint32_t(leaves.size()), sizeof(FCurveLeaf))};
        return true;
    }
} // namespace Asset
