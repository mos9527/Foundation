#include "Lightmap.hpp"
#include "Importer/Parallel.hpp"
#include <glm/gtc/packing.hpp>
#include <optional>
#include <xatlas.h>
#define STBRP_STATIC
#define STB_RECT_PACK_IMPLEMENTATION
#include <stb_rect_pack.h>

namespace Asset
{
    // Avoid starting a thread for just a few charts.
    static constexpr size_t MinTrianglesPerThread = 4096;

    // Use xatlas to unwrap a single mesh. Every instance shares its non-overlapping UV1 charts.
    // https://github.com/jpcy/xatlas
    // https://docs.unity.com/en-us/engine/6000.0/manual/lighting-overview/direct-and-indirect-lighting/lightmapping/lighting-gi-uvs/uvs
    static bool CookLocalUVs(Mesh const& mesh, Mesh& cooked, String& error, std::atomic<bool>* cancelled,
                             size_t threads)
    {
        if (cancelled && *cancelled)
            return false;
        if (!mesh.lightmapCharts.empty())
        {
            if (mesh.lightmapUV.size() != mesh.vertices.size() || mesh.lightmapCharts.size() * 3 != mesh.indices.size())
            {
                error = "Invalid cached lightmap UVs or chart count.";
                return false;
            }
            if (&cooked != &mesh)
                cooked = mesh;
            return true;
        }
        if (mesh.curve || mesh.vertices.empty() || mesh.vertices.size() > UINT32_MAX ||
            mesh.indices.empty() || mesh.indices.size() % 3 || mesh.indices.size() > UINT32_MAX ||
            std::ranges::any_of(mesh.indices, [&](uint32_t i) { return i >= mesh.vertices.size(); }))
        {
            error = "Invalid rigid mesh for lightmap UV generation.";
            return false;
        }

        // Same weld, cache and fetch remap as the render cook. Stay in FP32 here:
        // FP16 positions can collapse narrow bevels before xatlas sees them.
        FImportedMesh lod(GLOBAL_ALLOC);
        lod.vertices.assign(mesh.vertices.begin(), mesh.vertices.end());
        auto& indices = lod.lods.emplace_back(GLOBAL_ALLOC).indices;
        indices.assign(mesh.indices.begin(), mesh.indices.end());
        lod.Optimize();
        auto& vertices = lod.vertices;
        Vector<float3> positions(GLOBAL_ALLOC);
        positions.reserve(vertices.size());
        float extent = 0;
        for (auto& v : vertices)
        {
            auto p = v.position - vertices.front().position;
            if (!std::isfinite(dot(p, p)) || !std::isfinite(dot(v.normal, v.normal)))
            {
                error = "Non-finite vertex data for xatlas.";
                return false;
            }
            positions.push_back(p);
            extent = std::max(extent, length(p));
        }
        // xatlas uses an absolute area threshold.
        if (!(extent > 0) || !std::isfinite(8192.f / extent))
        {
            error = "Cannot unwrap a mesh with no finite surface extent.";
            return false;
        }
        for (auto& p : positions)
            p *= 8192.f / extent;

        auto atlas = std::unique_ptr<xatlas::Atlas, decltype(&xatlas::Destroy)>(xatlas::Create(uint32_t(threads)),
                                                                                xatlas::Destroy);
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
        xatlas::MeshDecl decl;
        decl.vertexCount = uint32_t(vertices.size());
        decl.vertexPositionData = positions.data();
        decl.vertexPositionStride = sizeof(float3);
        decl.vertexNormalData = &vertices.front().normal;
        decl.vertexNormalStride = sizeof(FVertex);
        decl.indexData = indices.data();
        decl.indexCount = uint32_t(indices.size());
        decl.indexFormat = xatlas::IndexFormat::UInt32;
        auto added = xatlas::AddMesh(atlas.get(), decl);
        if (added != xatlas::AddMeshError::Success)
        {
            error = Format("Cannot add mesh to xatlas. {}", xatlas::StringForEnum(added));
            return false;
        }
        // Fixed local density makes the mesh independent of atlas size and of all other instances.
        xatlas::PackOptions pack;
        pack.resolution = 512;
        pack.padding = 2;
        xatlas::Generate(atlas.get(), {}, pack);
        if (cancelled && *cancelled)
            return false;
        if (!atlas->width || !atlas->height || atlas->atlasCount != 1 || atlas->meshCount != 1 ||
            atlas->meshes[0].indexCount != indices.size())
        {
            error = "xatlas could not produce one local UV layout for this mesh.";
            return false;
        }
        auto& output = atlas->meshes[0];
        float2 span(atlas->width, atlas->height);
        Mesh result;
        result.importPart = mesh.importPart;
        result.lightmapAspect = span.x / span.y;
        result.vertices.resize(output.vertexCount);
        result.lightmapUV.resize(output.vertexCount);
        result.indices.resize(indices.size());
        result.lightmapCharts.resize(indices.size() / 3);
        for (size_t i = 0; i < output.vertexCount; ++i)
        {
            auto& v = output.vertexArray[i];
            if (v.xref >= vertices.size())
            {
                error = "Invalid vertex remap from xatlas.";
                return false;
            }
            result.vertices[i] = vertices[v.xref];
            // Match the UNORM16x2 stream used for GPU shading exactly.
            float2 uv = v.atlasIndex < 0 ? float2(0) : float2(v.uv[0], v.uv[1]) / span;
            result.lightmapUV[i] = glm::unpackUnorm2x16(glm::packUnorm2x16(uv));
        }
        for (size_t i = 0; i < indices.size(); ++i)
        {
            auto index = output.indexArray[i];
            if (index >= output.vertexCount || output.vertexArray[index].xref != indices[i])
            {
                error = Format("Invalid xatlas remap on triangle {}.", i / 3);
                return false;
            }
            result.indices[i] = index;
            if (i % 3 == 0)
            {
                auto& v = output.vertexArray[index];
                if (v.atlasIndex != 0)
                {
                    // Already quantized scene archives can contain collapsed triangles.
                    auto a = positions[indices[i]], b = positions[indices[i + 1]], c = positions[indices[i + 2]];
                    if (length(cross(b - a, c - a)) > 0)
                    {
                        error = Format("xatlas could not map triangle {}.", i / 3);
                        return false;
                    }
                }
                result.lightmapCharts[i / 3] = uint32_t(std::max(0, v.chartIndex));
            }
        }
        cooked = std::move(result);
        return true;
    }

    bool CookLightmapMesh(Mesh& mesh, String& error, std::atomic<bool>* cancelled)
    {
        auto threads = std::clamp<size_t>(mesh.indices.size() / 3 / MinTrianglesPerThread, 1, ImportConcurrency());
        return CookLocalUVs(mesh, mesh, error, cancelled, threads);
    }

    bool CookLightmapBatch(Span<Mesh const* const> sources, JobSystem* workers, String& error,
                           std::atomic<bool>* cancelled, std::function<void(size_t, Mesh&&)> const& finish)
    {
        if (cancelled && *cancelled)
            return false;
        Vector<size_t> order(GLOBAL_ALLOC);
        size_t totalTriangles = 0;
        for (size_t i = 0; i < sources.size(); ++i)
            if (sources[i])
            {
                order.push_back(i);
                totalTriangles += sources[i]->indices.size() / 3;
            }
        if (order.empty())
            return true;
        // Schedule large meshes first without changing receiver, upload or chart order.
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b)
        {
            return sources[a]->indices.size() > sources[b]->indices.size();
        });

        // Reserve extra xatlas threads only for meshes spanning multiple shares of the work.
        // Rounding the share up and the thread counts down keeps both levels within budget.
        size_t budget = workers ? workers->GetMaxConcurrency() : ImportConcurrency();
        size_t share = std::max(MinTrianglesPerThread, (totalTriangles + budget - 1) / budget);
        auto atlasThreads = [&](size_t i) { return std::max<size_t>(1, sources[i]->indices.size() / 3 / share); };
        size_t concurrency = budget;
        for (size_t i : order)
            concurrency -= atlasThreads(i) - 1;
        concurrency = std::min(concurrency, order.size());

        // The Editor supplies its import pool. Standalone cooks need helpers only on a cache miss.
        std::optional<JobSystem> local;
        if (!workers && concurrency > 1)
            workers = &local.emplace(JobSystemDesc{.workerCount = concurrency - 1, .allocator = GLOBAL_ALLOC,
                                                   .name = "Lightmap"});

        std::atomic_bool failed{};
        auto cook = [&](size_t slot)
        {
            if (failed)
                return;
            size_t i = order[slot];
            Mesh cooked;
            String diagnostic;
            if (!CookLocalUVs(*sources[i], cooked, diagnostic, cancelled, atlasThreads(i)))
            {
                if (!(cancelled && *cancelled) && !failed.exchange(true))
                    error = Format("Mesh {}. {}", i, diagnostic);
                return;
            }
            if (!failed && !(cancelled && *cancelled))
                finish(i, std::move(cooked));
        };
        ForEachImportItem(workers, "Cook lightmap mesh", order.size(), cancelled, cook, concurrency);
        return !failed && !(cancelled && *cancelled);
    }

    bool PackLightmapRects(FImportedScene const& scene, FLightmap& map, String& error,
                           std::atomic<bool>* cancelled, Vector<uint32_t>* triangles)
    {
        if (map.size < 8 || map.size > FLightmap::MaxSize || map.bindings.empty() || map.bindings.size() > INT_MAX)
        {
            error = "Rectangle packing needs a receiver and an atlas size of 8..4096.";
            return false;
        }
        Vector<glm::dvec2> dimensions(GLOBAL_ALLOC);
        Vector<uint32_t> chartCounts(GLOBAL_ALLOC);
        uint32_t chartBase = 1;
        double maxEdge = 0;
        for (auto& b : map.bindings)
        {
            if (cancelled && *cancelled)
                return false;
            auto& mesh = scene.meshes[b.primitive];
            mat3 linear(scene.nodes[scene.instances[b.instance].node].world);
            double worldArea = 0, uvArea = 0;
            uint32_t chartCount = 0;
            for (size_t i = 0; i < mesh.indices.size(); i += 3)
            {
                auto a = mesh.indices[i], c = mesh.indices[i + 1], d = mesh.indices[i + 2];
                auto p = mesh.vertices[a].position;
                worldArea += length(cross(linear * (mesh.vertices[c].position - p),
                                          linear * (mesh.vertices[d].position - p)));
                auto u = mesh.lightmapUV[c] - mesh.lightmapUV[a], v = mesh.lightmapUV[d] - mesh.lightmapUV[a];
                uvArea += std::abs(u.x * v.y - u.y * v.x);
                uint32_t chart = mesh.lightmapCharts[i / 3];
                if (chart >= LightmapPadding - chartBase)
                {
                    error = "Too many lightmap charts.";
                    return false;
                }
                if (triangles)
                    triangles->push_back(chartBase + chart);
                chartCount = std::max(chartCount, chart + 1);
            }
            chartBase += chartCount;
            chartCounts.push_back(chartCount);
            // Correct for empty space within each mesh rectangle as well as non-uniform instance scales.
            double area = worldArea / uvArea;
            glm::dvec2 size(std::sqrt(area * mesh.lightmapAspect), std::sqrt(area / mesh.lightmapAspect));
            if (!(size.x > 0 && size.y > 0 && std::isfinite(size.x + size.y)))
            {
                error = Format("Invalid receiver area on instance {}.", b.instance);
                return false;
            }
            dimensions.push_back(size);
            maxEdge = std::max({maxEdge, size.x, size.y});
        }

        // Skyline packing never rotates a receiver. Search a common density and keep the best successful
        // placement. The two-texel outer gutter is in final atlas pixels, independent of local chart padding.
        constexpr int border = 2;
        Vector<stbrp_rect> rects(dimensions.size(), GLOBAL_ALLOC);
        Vector<stbrp_node> nodes(map.size, GLOBAL_ALLOC);
        // Very small objects may still have many islands. Budget up to a 6x6 footprint
        // per island, capped at a fifth of the atlas. Relax this floor on tight layouts.
        double perChart = std::min(36., .2 * map.size * map.size / (chartBase - 1));
        double hi = (map.size - 2 * border + 1) / maxEdge, lo = 0;
        const double initial = hi;
        for (int attempt = 0; attempt < 16; ++attempt)
        {
            if (cancelled && *cancelled)
                return false;
            double density = (lo + hi) * .5;
            for (size_t i = 0; i < dimensions.size(); ++i)
            {
                auto size = dimensions[i] * density;
                double minArea = chartCounts[i] * perChart * std::min(1., 4 * density / initial);
                if (size.x * size.y < minArea)
                    size *= std::sqrt(minArea / (size.x * size.y));
                auto pixels = [&](double edge) { return std::max(2, int(std::min(edge, double(map.size)))) + 2 * border; };
                rects[i] = {int(i), pixels(size.x), pixels(size.y)};
            }
            stbrp_context context;
            stbrp_init_target(&context, map.size, map.size, nodes.data(), int(nodes.size()));
            if (!stbrp_pack_rects(&context, rects.data(), int(rects.size())))
            {
                hi = density;
                continue;
            }
            lo = density;
            for (auto& r : rects)
            {
                auto& b = map.bindings[r.id];
                // Map local UV1 into the instance rectangle inside its gutter, as in Unity lightmapScaleOffset.
                // https://docs.unity3d.com/6000.0/Documentation/ScriptReference/Renderer-lightmapScaleOffset.html
                b.scale = float2(r.w - 2 * border, r.h - 2 * border) / float(map.size);
                b.offset = float2(r.x + border, r.y + border) / float(map.size);
            }
        }
        if (lo > 0)
            return true;
        error = "Atlas too small for the receiver rectangles and two-texel borders. Increase the atlas size.";
        return false;
    }
} // namespace Asset
