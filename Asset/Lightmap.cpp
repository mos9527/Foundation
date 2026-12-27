#include "Lightmap.hpp"
#include <Core/Hash.hpp>
#include <glm/gtc/packing.hpp>

namespace Asset
{
    bool PackLightmapRects(FImportedScene const& scene, FLightmap& map, String& error, std::atomic<bool>* cancelled,
                           Vector<uint32_t>* triangles);

    static bool GenerateUVs(FImportedScene const& scene, LightmapLayout layout)
    {
        return layout == LightmapLayout::Unwrap ||
            (layout == LightmapLayout::Auto &&
             std::none_of(scene.instances.begin(), scene.instances.end(), [&](auto& instance)
             {
                 auto& mesh = scene.meshes[instance.mesh];
                 return !mesh.lightmapUV.empty() && mesh.lightmapCharts.empty();
             }));
    }

    bool CookLightmapMeshes(FImportedScene& scene, LightmapLayout layout, String& error, std::atomic<bool>* cancelled)
    {
        for (auto& inst : scene.instances)
            if (inst.mesh >= scene.meshes.size() || inst.node < 0 || size_t(inst.node) >= scene.nodes.size() ||
                inst.skin >= 0 || scene.meshes[inst.mesh].curve)
            {
                error = "The static lightmapper supports rigid triangle geometry only.";
                return false;
            }
        if (!GenerateUVs(scene, layout))
            return true;
        // Instances sharing a mesh must never cook into the same slot concurrently.
        Vector<Mesh const*> sources(scene.meshes.size(), nullptr, GLOBAL_ALLOC);
        for (auto& inst : scene.instances)
        {
            auto& mesh = scene.meshes[inst.mesh];
            if (mesh.lightmapCharts.empty())
                sources[inst.mesh] = &mesh;
            else if (!CookLightmapMesh(mesh, error, cancelled))
            {
                if (!error.empty())
                    error = Format("Mesh {}. {}", inst.mesh, error);
                return false;
            }
        }
        return CookLightmapBatch(sources, nullptr, error, cancelled,
                                 [&](size_t i, Mesh&& mesh) { scene.meshes[i] = std::move(mesh); });
    }

    uint64_t LightmapSourceHash(FImportedScene const& scene)
    {
        auto h = kFNV1a64OffsetBasis;
        auto value = [&](auto const& v) { h = FNV1a64CombineBytes(h, &v, sizeof(v)); };
        for (auto& m : scene.meshes)
        {
            value(m.vertices.ContentID());
            value(m.indices.ContentID());
            value(m.lightmapUV.ContentID());
        }
        for (auto& i : scene.instances)
        {
            value(i.node);
            value(i.mesh);
            value(i.material);
            value(scene.nodes[i.node].world);
        }
        value(uint64_t(scene.materials.size()));
        for (auto& material : scene.materials)
            h = FNV1a64CombineBytes(h, &material, kMaterialBakeBytes);
        for (auto& t : scene.textures)
        {
            value(t.image->GetWidth());
            value(t.image->GetHeight());
            value(t.image->GetFormat());
            value(t.image->bytes.ContentID());
        }
        value(scene.environment);
        value(scene.environmentPower);
        for (auto& l : scene.lights)
        {
            value(scene.nodes[l.node].world);
            value(l.light);
            value(l.EffectivePower());
            value(l.normalizePower);
        }
        return h;
    }

    bool MatchesLightmap(FImportedScene const& scene, FLightmap const& map)
    {
        if (map.sourceHash != LightmapSourceHash(scene))
            return false;
        for (auto& b : map.bindings)
        {
            if (b.instance >= scene.instances.size() || scene.instances[b.instance].mesh != b.primitive)
                return false;
            auto& m = scene.meshes[b.primitive];
            if (m.lightmapUV.size() != m.vertices.size())
                return false;
        }
        return true;
    }

    namespace
    {
        struct Receiver
        {
            FLightmapSurface surface;
            uint32_t material;
            float2 uv;
            float3 tangent, bitangent;
            uint32_t chart;
        };

        // Homogeneous edge equations give opposite signs on a shared edge.
        // Assign points on the edge to only one triangle, even on mirrored islands.
        struct Edge
        {
            glm::dvec3 abc;
            Edge(glm::dvec2 a, glm::dvec2 b) : abc(a.y - b.y, b.x - a.x, a.x * b.y - a.y * b.x) {}
            double Eval(glm::dvec2 p) const { return abc.x * p.x + abc.y * p.y + abc.z; }
            bool Inside(double v) const { return v > 0 || (v == 0 && (abc.x > 0 || (abc.x == 0 && abc.y > 0))); }
        };

        // A long, narrow chart tip can intersect several texels without
        // covering a center. Find a sample on the nearest edge for those texels.
        float3 EdgeWeights(const glm::dvec2* p, glm::dvec2 center)
        {
            double best = std::numeric_limits<double>::max();
            float3 weights(0);
            for (int i = 0; i < 3; ++i)
            {
                int j = (i + 1) % 3;
                auto edge = p[j] - p[i];
                double t = clamp(dot(center - p[i], edge) / dot(edge, edge), 0., 1.);
                auto delta = p[i] + t * edge - center;
                double distance = dot(delta, delta);
                if (distance < best)
                {
                    best = distance;
                    weights = float3(0);
                    weights[i] = float(1 - t);
                    weights[j] = float(t);
                }
            }
            // Stay just inside the surface at shared world-space edges.
            return mix(weights, float3(1.f / 3), .0001f);
        }

        template <class Fn>
        bool Rasterize(FImportedScene const& scene, FLightmap const& map, uint32_t size, Vector<uint8_t>& covered,
                       String& error, Fn visit, Span<const uint32_t> triangles = {})
        {
            if (!size || size > FLightmap::MaxSize || map.bindings.empty())
            {
                error = "Supply a valid atlas size and at least one static mesh with TEXCOORD_1.";
                return false;
            }
            covered.assign(size_t(size) * size, 0);
            Vector<Receiver> subpixel(GLOBAL_ALLOC);
            size_t firstIndex = 0;
            for (auto& binding : map.bindings)
            {
                if (binding.instance >= scene.instances.size() ||
                    scene.instances[binding.instance].mesh != binding.primitive)
                {
                    error = "Lightmap binding does not match the scene.";
                    return false;
                }
                auto& instance = scene.instances[binding.instance];
                auto& mesh = scene.meshes[instance.mesh];
                auto world = scene.nodes[instance.node].world;
                float det = determinant(mat3(world));
                if (mesh.lightmapUV.size() != mesh.vertices.size() || !(std::abs(det) > 0) || !std::isfinite(det))
                {
                    error = Format("Invalid transform or missing UV1 on instance {}.", binding.instance);
                    return false;
                }
                auto normalMatrix = transpose(inverse(mat3(world)));
                auto frame = PositionFrame(VertexBounds({mesh.vertices.data(), mesh.vertices.size()}));
                size_t written = 0;
                for (size_t first = 0; first < mesh.indices.size(); first += 3)
                {
                    glm::dvec2 p[3];
                    FVertex vertex[3];
                    float3 original[3];
                    for (int i = 0; i < 3; ++i)
                    {
                        auto index = mesh.indices[first + i];
                        float2 uv = mesh.lightmapUV[index];
                        if (!(uv.x >= 0 && uv.x <= 1 && uv.y >= 0 && uv.y <= 1))
                        {
                            error = Format("UV1 outside the unit square on instance {}, vertex {}.", binding.instance,
                                           index);
                            return false;
                        }
                        p[i] = glm::dvec2(uv * binding.scale + binding.offset) * double(size);
                        vertex[i] = mesh.vertices[index];
                        original[i] = float3(world * float4(vertex[i].position, 1));
                        // Match the SNORM positions used to build the acceleration structure.
                        FQVertex q{};
                        q.PackPosition(vertex[i].position, frame);
                        auto pos = q.Position(frame);
                        vertex[i].position = float3(world * float4(pos, 1));
                    }
                    double area = Edge(p[0], p[1]).Eval(p[2]);
                    if (area < 0)
                    {
                        std::swap(p[1], p[2]);
                        std::swap(vertex[1], vertex[2]);
                        std::swap(original[1], original[2]);
                    }
                    auto& a = vertex[0];
                    auto& b = vertex[1];
                    auto& c = vertex[2];
                    float3 ng = cross(b.position - a.position, c.position - a.position);
                    // Very fine bevels may collapse in the BLAS but remain visible in
                    // the exported full-precision geometry.
                    if (dot(ng, ng) == 0)
                    {
                        ng = cross(original[1] - original[0], original[2] - original[0]);
                        if (dot(ng, ng) == 0)
                            continue;
                        for (int i = 0; i < 3; ++i)
                            vertex[i].position = original[i];
                    }
                    if (area == 0)
                    {
                        // A generated sub-texel sliver may collapse in the UNORM16 stream.
                        if (map.meshLocal)
                            continue;
                        error = Format("Degenerate UV1 on instance {}, triangle {}.", binding.instance, first / 3);
                        return false;
                    }
                    ng = normalize(ng) * ((area < 0) != (det < 0) ? -1.f : 1.f);
                    auto receiver = [&](uint32_t pixel, float3 weights)
                    {
                        auto interpolate = [&](auto field)
                        { return (a.*field) * weights.x + (b.*field) * weights.y + (c.*field) * weights.z; };
                        float3 normal = normalMatrix * interpolate(&FVertex::normal);
                        normal = dot(normal, normal) > 1.e-16f ? normalize(normal) : ng;
                        float3 t = mat3(world) * interpolate(&FVertex::tangent);
                        t -= normal * dot(normal, t);
                        if (dot(t, t) > 1.e-16f)
                            t = normalize(t);
                        float flip = interpolate(&FVertex::bitangentSign) * det < 0 ? -1.f : 1.f;
                        return Receiver{{interpolate(&FVertex::position), pixel, ng, normal},
                                        uint32_t(instance.material),
                                        interpolate(&FVertex::uv),
                                        t,
                                        cross(normal, t) * flip,
                                        triangles.empty() ? binding.instance + 1 :
                                            triangles[(firstIndex + first) / 3]};
                    };
                    Edge e0(p[1], p[2]), e1(p[2], p[0]), e2(p[0], p[1]);
                    auto lo = glm::ivec2(max(floor(min(p[0], min(p[1], p[2]))), glm::dvec2(0)));
                    auto hi = glm::ivec2(min(floor(max(p[0], max(p[1], p[2]))), glm::dvec2(size - 1)));
                    for (int y = lo.y; y <= hi.y; ++y)
                        for (int x = lo.x; x <= hi.x; ++x)
                        {
                            glm::dvec2 pos(x + .5, y + .5);
                            double u = e0.Eval(pos), v = e1.Eval(pos), w = e2.Eval(pos);
                            uint32_t pixel = y * size + x;
                            if (!e0.Inside(u) || !e1.Inside(v) || !e2.Inside(w))
                            {
                                // Triangle vs. texel SAT. The bounding box already
                                // handled X/Y. Test the remaining three edge normals.
                                auto touches = [](const Edge& e, double d)
                                { return d >= -.5 * (std::abs(e.abc.x) + std::abs(e.abc.y)); };
                                if (!covered[pixel] && touches(e0, u) && touches(e1, v) && touches(e2, w))
                                {
                                    // A center hit from a later triangle takes priority.
                                    covered[pixel] = 2;
                                    subpixel.push_back(receiver(pixel, EdgeWeights(p, pos)));
                                    ++written;
                                }
                                continue;
                            }
                            if (covered[pixel] == 1)
                            {
                                auto const& name = scene.nodes[instance.node].name;
                                auto object = name.empty() ? Format("instance {}", binding.instance)
                                                           : Format("'{}' (instance {})", name, binding.instance);
                                if (map.meshLocal)
                                    error = Format("Generated UV1 overlaps on {} at texel ({}, {}). "
                                                   "Check for overlapping faces or non-manifold edges. "
                                                   "To exclude this mesh in the editor, turn off "
                                                   "Baked lighting > Contribute to baked GI.",
                                                   object, x, y);
                                else
                                    error = Format("Overlapping UV1 on {} at texel ({}, {}). "
                                                   "Supply unique UVs or use --unwrap. Use --grid to separate instances.",
                                                   object, x, y);
                                return false;
                            }
                            covered[pixel] = 1;
                            ++written;
                            float3 weights = float3(u, v, w) / float(std::abs(area));
                            visit(receiver(pixel, weights));
                        }
                }
                if (!written)
                {
                    error = Format("No covered texels on instance {}. Increase atlas resolution.", binding.instance);
                    return false;
                }
                firstIndex += mesh.indices.size();
            }
            for (auto& r : subpixel)
                if (covered[r.surface.pixel] == 2)
                {
                    covered[r.surface.pixel] = 1;
                    visit(r);
                }
            return true;
        }

        template <class T>
        void Dilate(Vector<T>& pixels, Vector<uint8_t>& mask, uint32_t size, uint32_t width,
                    Span<uint32_t> charts = {})
        {
            // Only copy from a preceding ring, never propagate across a row in one pass.
            for (uint32_t ring = 1; ring <= width; ++ring)
                for (uint32_t y = 0; y < size; ++y)
                    for (uint32_t x = 0; x < size; ++x)
                    {
                        uint32_t i = y * size + x;
                        if (mask[i])
                            continue;
                        for (uint32_t j :
                             {x ? i - 1 : i, x + 1 < size ? i + 1 : i, y ? i - size : i, y + 1 < size ? i + size : i})
                            if (mask[j] && mask[j] <= ring)
                            {
                                pixels[i] = pixels[j];
                                if (!charts.empty())
                                    charts[i] = charts[j] | LightmapPadding;
                                mask[i] = uint8_t(ring + 1);
                                break;
                            }
                    }
        }

        // ImportGltf supplies uncompressed RGBA8 material textures. Decode sRGB
        // before bilinear filtering, with the renderer's repeat address mode.
        float4 Texture(FImportedScene const& scene, uint32_t index, GSUVTransform const& t, float2 uv)
        {
            if (index == UINT32_MAX)
                return float4(1);
            uv *= t.scale;
            if (t.rotation != 0)
            {
                float c = std::cos(t.rotation), s = std::sin(t.rotation);
                uv = {c * uv.x - s * uv.y, s * uv.x + c * uv.y};
            }
            auto& tex = *scene.textures[index].image;
            int w = tex.GetWidth(), h = tex.GetHeight();
            float2 p = fract(uv + t.offset) * float2(w, h) - .5f;
            auto start = glm::ivec2(floor(p));
            auto sample = [&](int dx, int dy)
            {
                int x = (start.x + dx + w) % w, y = (start.y + dy + h) % h;
                auto* b = tex.bytes.data() + 4 * (size_t(y) * w + x);
                auto c = float4(b[0], b[1], b[2], b[3]) / 255.f;
                if (tex.GetFormat() == RHIResourceFormat::R8G8B8A8Srgb)
                    for (int i = 0; i < 3; ++i)
                        c[i] = c[i] <= .04045f ? c[i] / 12.92f : std::pow((c[i] + .055f) / 1.055f, 2.4f);
                return c;
            };
            float2 f = fract(p);
            return mix(mix(sample(0, 0), sample(1, 0), f.x), mix(sample(0, 1), sample(1, 1), f.x), f.y);
        }
    } // namespace

    bool PrepareLightmap(FImportedScene& scene, LightmapLayout layout, FLightmap& map,
                         Vector<FLightmapSurface>& surfaces, String& error, std::atomic<bool>* cancelled,
                         Vector<uint32_t>* charts)
    {
        map.bindings.clear();
        surfaces.clear();
        if (charts)
            charts->clear();
        if (!CookLightmapMeshes(scene, layout, error, cancelled))
            return false;
        map.meshLocal = GenerateUVs(scene, layout);
        for (uint32_t i = 0; i < scene.instances.size(); ++i)
        {
            auto& inst = scene.instances[i];
            if (!scene.meshes[inst.mesh].lightmapUV.empty())
                map.bindings.push_back({i, inst.mesh});
        }
        Vector<uint32_t> triangles(GLOBAL_ALLOC);
        if (map.meshLocal && !PackLightmapRects(scene, map, error, cancelled, charts ? &triangles : nullptr))
            return false;
        if (layout == LightmapLayout::Grid && !map.bindings.empty())
        {
            uint32_t columns = uint32_t(std::ceil(std::sqrt(double(map.bindings.size()))));
            if (map.size / columns <= 4)
            {
                error = "Atlas too small for a two-texel grid border.";
                return false;
            }
            float tile = float(map.size / columns);
            for (uint32_t i = 0; i < map.bindings.size(); ++i)
            {
                map.bindings[i].scale = float2((tile - 4) / map.size);
                map.bindings[i].offset = (float2(i % columns, i / columns) * tile + 2.f) / float(map.size);
            }
        }
        map.sourceHash = LightmapSourceHash(scene);
        Vector<uint8_t> covered(GLOBAL_ALLOC);
        if (charts && map.size <= FLightmap::MaxSize)
            charts->assign(size_t(map.size) * map.size, 0);
        return Rasterize(scene, map, map.size, covered, error,
                         [&](Receiver const& r)
                         {
                             surfaces.push_back(r.surface);
                             if (charts)
                                 (*charts)[r.surface.pixel] = r.chart;
                         }, triangles);
    }

    void PadLightmap(FLightmap& map, Span<const FLightmapSurface> surfaces, Span<uint32_t> charts)
    {
        CHECK(charts.empty() || charts.size() == map.texels.size());
        Vector<uint8_t> mask(map.texels.size(), GLOBAL_ALLOC);
        for (auto& s : surfaces)
            mask[s.pixel] = 1;
        Dilate(map.texels, mask, map.size, 2, charts);
    }

    float3 LightmapDirection(FLightmapSample const& sh)
    {
        const float3 lum(.2126f, .7152f, .0722f);
        float a = .28209479f * dot(lum, sh.dc);
        float3 b = .48860251f * float3(dot(lum, sh.x), dot(lum, sh.y), dot(lum, sh.z));
        auto d = a > 1.e-6f ? b / std::max(a, length(b) / .98f) : float3(0);
        float3 rgb = .5f + .5f * d;
        for (int k = 0; k < 3; ++k)
            rgb[k] = glm::unpackHalf1x16(glm::packHalf1x16(rgb[k]));
        return rgb;
    }

    bool ResolveLightmap(FImportedScene const& scene, FLightmap const& map, LightmapOutput target, uint32_t size,
                         Vector<float4>& image, String& error)
    {
        if (!map.Valid() || !MatchesLightmap(scene, map))
        {
            error = "Lightmap does not match the source scene, material or UV data.";
            return false;
        }
        if (target == LightmapOutput::Unlit && map.indirectOnly)
        {
            error = "Unlit export needs a full static diffuse bake.";
            return false;
        }
        for (auto& texture : scene.textures)
            if (texture.image->GetFormat() != RHIResourceFormat::R8G8B8A8Unorm &&
                texture.image->GetFormat() != RHIResourceFormat::R8G8B8A8Srgb)
            {
                error = "CPU lightmap export expects RGBA8 source textures.";
                return false;
            }
        if (!size || size > FLightmap::MaxSize)
        {
            error = "Invalid export size.";
            return false;
        }
        image.assign(size_t(size) * size, float4(0));
        Vector<uint8_t> covered(GLOBAL_ALLOC);
        bool ok =
            Rasterize(scene, map, size, covered, error,
                      [&](Receiver const& r)
                      {
                          uint32_t i = r.surface.pixel;
                          auto sh = size == map.size ? map.texels[i].Unpack()
                                                     : map.Sample((float2(i % size, i / size) + .5f) / float(size));
                          auto n = r.surface.normal;
                          auto& pixel = image[i];
                          if (target == LightmapOutput::Irradiance)
                              pixel = float4(sh.reference, 1);
                          else if (target == LightmapOutput::Direction)
                          {
                              auto rgb = LightmapDirection(sh);
                              pixel = float4(rgb, .5f + dot(n, rgb - .5f));
                          }
                          else
                          {
                              auto& m = scene.materials[r.material];
                              auto base = m.baseColorFactor * Texture(scene, m.baseColorTexture, m.baseColorUV, r.uv);
                              float metal = m.metallicFactor *
                                  Texture(scene, m.metallicRoughnessTexture, m.metallicRoughnessUV, r.uv).z;
                              float3 lighting = sh.reference;
                              if (m.normalTexture != UINT32_MAX)
                              {
                                  auto normal = Texture(scene, m.normalTexture, m.normalUV, r.uv);
                                  auto xy = (float2(normal) * 2.f - 1.f) * m.normalScale;
                                  auto mapped = r.tangent * xy.x + r.bitangent * xy.y +
                                      n * std::sqrt(std::max(0.f, 1 - dot(xy, xy)));
                                  if (dot(mapped, mapped) > 1.e-16f)
                                      lighting = sh.Evaluate(normalize(mapped));
                              }
                              float3 emission = m.emissiveFactor *
                                  float3(Texture(scene, m.emissiveTexture, m.emissiveUV, r.uv));
                              pixel = float4(float3(base) * (1 - clamp(metal, 0.f, 1.f)) * lighting + emission, base.w);
                          }
                      });
        if (ok)
            Dilate(image, covered, size, std::clamp(2 * size / map.size, 2u, 16u));
        return ok;
    }
} // namespace Asset
