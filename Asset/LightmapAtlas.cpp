#include <memory>
#include <xatlas.h>
#include "Lightmap.hpp"

namespace Asset
{
    // Supply one mesh per instance. Two instances can have different world
    // surface areas, UV placements and baked lighting even when they share a BLAS.
    bool UnwrapLightmap(FImportedScene const& scene, FLightmap& map, String& error, std::atomic<bool>* cancelled)
    {
        if (map.size < 8 || map.size > FLightmap::MaxSize || map.bindings.empty())
        {
            error = "Automatic UV generation needs a static receiver and an atlas size of 8..4096.";
            return false;
        }
        struct Vertex
        {
            float3 position, normal;
        };
        size_t corners = 0;
        float extent = 0;
        for (auto& b : map.bindings)
        {
            auto& mesh = scene.meshes[b.primitive];
            mat3 linear(scene.nodes[scene.instances[b.instance].node].world);
            float det = determinant(linear);
            if (mesh.vertices.empty() || mesh.vertices.size() > UINT32_MAX || mesh.indices.empty() ||
                mesh.indices.size() % 3 || mesh.indices.size() > UINT32_MAX - corners || !std::isfinite(det) ||
                det == 0)
            {
                error = Format("Invalid mesh or transform for xatlas on instance {}.", b.instance);
                return false;
            }
            corners += mesh.indices.size();
            for (auto& vertex : mesh.vertices)
            {
                auto delta = linear * (vertex.position - mesh.vertices[0].position);
                extent = std::max(extent, length(delta));
            }
        }
        // xatlas uses an absolute area threshold. A single scene-wide scale
        // keeps small bevels above it while preserving relative texel density.
        const float scale = extent > 0 ? 8192.f / extent : 0;
        if (!(scale > 0) || !std::isfinite(scale))
        {
            error = "Cannot unwrap a scene with no finite surface extent.";
            return false;
        }
        auto atlas = std::unique_ptr<xatlas::Atlas, decltype(&xatlas::Destroy)>(xatlas::Create(), xatlas::Destroy);
        if (!atlas)
        {
            error = "Could not create xatlas context.";
            return false;
        }
        if (cancelled)
            xatlas::SetProgressCallback(atlas.get(), [](xatlas::ProgressCategory, int, void* user)
            {
                return !static_cast<std::atomic<bool>*>(user)->load(std::memory_order_relaxed);
            }, cancelled);
        Vector<Vertex> vertices(GLOBAL_ALLOC);
        for (auto& b : map.bindings)
        {
            auto& mesh = scene.meshes[b.primitive];
            mat3 linear(scene.nodes[scene.instances[b.instance].node].world);
            auto normalMatrix = transpose(inverse(linear)) * (determinant(linear) < 0 ? -1.f : 1.f);
            if (cancelled && *cancelled)
                return false;
            vertices.clear();
            vertices.reserve(mesh.vertices.size());
            for (auto& v : mesh.vertices)
            {
                float3 p = linear * (v.position - mesh.vertices[0].position) * scale;
                float3 n = normalMatrix * v.normal;
                if (!std::isfinite(dot(p, p)) || !std::isfinite(dot(n, n)))
                {
                    error = Format("Invalid vertex data for xatlas on instance {}.", b.instance);
                    return false;
                }
                vertices.push_back({p, dot(n, n) > 0 ? normalize(n) : float3(0)});
            }

            xatlas::MeshDecl decl;
            decl.vertexCount = uint32_t(vertices.size());
            decl.vertexPositionData = &vertices.front().position;
            decl.vertexNormalData = &vertices.front().normal;
            decl.vertexPositionStride = decl.vertexNormalStride = sizeof(Vertex);
            decl.indexData = mesh.indices.data();
            decl.indexCount = uint32_t(mesh.indices.size());
            decl.indexFormat = xatlas::IndexFormat::UInt32;
            auto result = xatlas::AddMesh(atlas.get(), decl, uint32_t(map.bindings.size()));
            if (result != xatlas::AddMeshError::Success)
            {
                error = Format("Cannot add instance {} to xatlas. {}", b.instance, xatlas::StringForEnum(result));
                return false;
            }
        }
        xatlas::ComputeCharts(atlas.get());
        if (cancelled && *cancelled)
            return false;
        xatlas::PackOptions pack;
        pack.resolution = map.size;
        pack.maxChartSize = map.size;
        pack.padding = 2;
        // Estimate density first. The estimate can exceed the requested
        // resolution. Repack at reduced density instead of shrinking gutters.
        xatlas::PackCharts(atlas.get(), pack);
        if (cancelled && *cancelled)
            return false;
        uint32_t span = std::max(atlas->width, atlas->height);
        for (int attempt = 0; span > map.size && attempt < 6; ++attempt)
        {
            pack.resolution = 0;
            pack.texelsPerUnit = atlas->texelsPerUnit * (.96f * map.size / span);
            xatlas::PackCharts(atlas.get(), pack);
            if (cancelled && *cancelled)
                return false;
            span = std::max(atlas->width, atlas->height);
        }
        if (!span || span > map.size || atlas->atlasCount != 1 || atlas->meshCount != map.bindings.size())
        {
            error = Format("xatlas could not fit all charts with padding in one {}x{} atlas. Increase --size.",
                           map.size, map.size);
            return false;
        }
        Vector<float2> uv(GLOBAL_ALLOC);
        uv.reserve(corners);
        for (size_t i = 0; i < map.bindings.size(); ++i)
        {
            auto& b = map.bindings[i];
            auto& input = scene.meshes[b.primitive];
            auto& output = atlas->meshes[i];
            if (output.indexCount != input.indices.size())
            {
                error = Format("xatlas changed the triangle count on instance {}.", b.instance);
                return false;
            }
            for (uint32_t j = 0; j < output.indexCount; ++j)
            {
                auto& v = output.vertexArray[output.indexArray[j]];
                if (v.xref != input.indices[j] || v.atlasIndex != 0)
                {
                    error = Format("xatlas could not map instance {}, triangle {}. Check for collapsed faces.",
                                   b.instance, j / 3);
                    return false;
                }
                uv.push_back(float2(v.uv[0], v.uv[1]) / float(span));
            }
        }
        map.cornerUV = std::move(uv);
        return true;
    }
} // namespace Asset
