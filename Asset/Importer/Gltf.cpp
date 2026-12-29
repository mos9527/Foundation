#include "Gltf.hpp"
#include "Parallel.hpp"
#include <Resource/SceneFlags.h>
#define CGLTF_IMPLEMENTATION
#include "GltfFiles.hpp"
#include <meshoptimizer.h>
#include <stb_image.h>
#include <glm/gtc/type_ptr.hpp>
#include <glm/gtc/packing.hpp>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <climits>
#include <cstring>
namespace Asset
{
    namespace
    {
        String Label(const char* name, StringView prefix, size_t i)
        {
            return name && *name ? String(name) : Format("{} {}", prefix, i);
        }

        // Each view is one tightly packed, x-fastest R16F grid. Instances share
        // the texture but keep their own local bounds and scattering parameters.
        bool ReadVolume(cgltf_foundation_volume const& src, int node, FImportedScene& scene,
                        Map<size_t, size_t>& grids, cgltf_data const& data)
        {
            auto view = src.buffer_view;
            if (!view || view->stride || !std::isfinite(src.density_scale) || src.density_scale < 0 ||
                !(std::abs(src.anisotropy) < 1))
                return false;
            size_t bytes = 2;
            for (int k = 0; k < 3; ++k)
            {
                float n = src.resolution[k];
                if (!(n >= 1 && n <= 2048 && n == std::floor(n)) ||
                    !std::isfinite(src.bounds_min[k]) || !std::isfinite(src.bounds_max[k]) ||
                    !(src.bounds_min[k] < src.bounds_max[k]) || !(src.albedo[k] >= 0 && src.albedo[k] <= 1) ||
                    !std::isfinite(src.emission_color[k]) || src.emission_color[k] < 0)
                    return false;
                bytes *= size_t(n);
            }
            if (bytes != view->size || bytes > 512u * 1024 * 1024 ||
                !view->buffer || view->offset > view->buffer->size || bytes > view->buffer->size - view->offset)
                return false;
            auto w = uint32_t(src.resolution[0]), h = uint32_t(src.resolution[1]), d = uint32_t(src.resolution[2]);
            Volume v{.node = node, .boundsMin = glm::make_vec3(src.bounds_min), .boundsMax = glm::make_vec3(src.bounds_max),
                     .densityScale = src.density_scale, .albedo = glm::make_vec3(src.albedo),
                     .emissionColor = glm::make_vec3(src.emission_color), .anisotropy = src.anisotropy};
            auto [it, fresh] = grids.try_emplace(size_t(view - data.buffer_views), scene.volumes.size());
            if (fresh)
            {
                auto pixels = cgltf_buffer_view_data(view);
                if (!pixels)
                    return false;
                // Nonnegative finite half values sort in the same order as their bit patterns.
                uint16_t peak = 0;
                for (size_t offset = 0; offset < bytes; offset += 2)
                {
                    uint16_t bits = uint16_t(pixels[offset] | (pixels[offset + 1] << 8));
                    if (bits >= 0x7c00)
                        return false;
                    peak = std::max(peak, bits);
                }
                auto tex = ConstructShared<FTexture>(GLOBAL_ALLOC, GLOBAL_ALLOC);
                tex->Initialize(RHIResourceFormat::R16SignedFloat, RHITextureDimension::E3D, w, h, d);
                tex->bytes.resize(bytes);
                std::memcpy(tex->bytes.data(), pixels, bytes);
                v.densityTexture = uint32_t(scene.textures.size());
                v.maxDensity = glm::unpackHalf1x16(peak);
                scene.textures.push_back({std::move(tex)});
            }
            else
            {
                auto const& first = scene.volumes[it->second];
                v.densityTexture = first.densityTexture;
                v.maxDensity = first.maxDensity;
                auto& tex = scene.textures[v.densityTexture].image;
                if (tex->GetWidth() != w || tex->GetHeight() != h || tex->GetDepth() != d)
                    return false;
            }
            scene.volumes.push_back(v);
            return true;
        }

        bool DecodeMeshoptViews(cgltf_data& file)
        {
            for (size_t i = 0; i < file.buffer_views_count; ++i)
            {
                auto& view = file.buffer_views[i];
                if (!view.has_meshopt_compression)
                    continue;
                auto const& c = view.meshopt_compression;
                if (!c.buffer || !c.buffer->data || c.offset > c.buffer->size || c.size > c.buffer->size - c.offset ||
                    !c.stride || c.count > SIZE_MAX / c.stride || c.count * c.stride != view.size)
                    return false;
                view.data = file.memory.alloc_func(file.memory.user_data, view.size);
                if (!view.data)
                    return false;
                auto* bytes = static_cast<unsigned char const*>(c.buffer->data) + c.offset;
                int result;
                switch (c.mode)
                {
                case cgltf_meshopt_compression_mode_attributes:
                    result = meshopt_decodeVertexBuffer(view.data, c.count, c.stride, bytes, c.size);
                    break;
                case cgltf_meshopt_compression_mode_triangles:
                    result = meshopt_decodeIndexBuffer(view.data, c.count, c.stride, bytes, c.size);
                    break;
                case cgltf_meshopt_compression_mode_indices:
                    result = meshopt_decodeIndexSequence(view.data, c.count, c.stride, bytes, c.size);
                    break;
                default:
                    return false;
                }
                if (result != 0)
                    return false;
                switch (c.filter)
                {
                case cgltf_meshopt_compression_filter_none:
                    break;
                case cgltf_meshopt_compression_filter_color:
                    meshopt_decodeFilterColor(view.data, c.count, c.stride);
                    break;
                case cgltf_meshopt_compression_filter_octahedral:
                    meshopt_decodeFilterOct(view.data, c.count, c.stride);
                    break;
                case cgltf_meshopt_compression_filter_quaternion:
                    meshopt_decodeFilterQuat(view.data, c.count, c.stride);
                    break;
                case cgltf_meshopt_compression_filter_exponential:
                    meshopt_decodeFilterExp(view.data, c.count, c.stride);
                    break;
                default:
                    return false;
                }
            }
            return true;
        }

        Vector<float> Values(cgltf_accessor const* a)
        {
            Vector<float> out(GLOBAL_ALLOC);
            if (a)
            {
                out.resize(cgltf_accessor_unpack_floats(a, nullptr, 0));
                cgltf_accessor_unpack_floats(a, out.data(), out.size());
            }
            return out;
        }
        float3 Unit(float3 v, float3 fallback)
        {
            float l = dot(v, v);
            return l > 1e-14f ? v / std::sqrt(l) : fallback;
        }
        float3 Tangent(float3 n)
        {
            return Unit(cross(std::abs(n.y) < .9f ? float3(0, 1, 0) : float3(1, 0, 0), n), float3(1, 0, 0));
        }

        cgltf_accessor const* CurveRadius(cgltf_primitive const& p)
        {
            if (p.type != cgltf_primitive_type_lines && p.type != cgltf_primitive_type_line_strip &&
                p.type != cgltf_primitive_type_line_loop)
                return nullptr;
            for (size_t i = 0; i < p.attributes_count; ++i)
            {
                auto const& attr = p.attributes[i];
                if (attr.type == cgltf_attribute_type_custom && attr.name && std::strcmp(attr.name, "_RADIUS") == 0)
                    return attr.data;
            }
            return nullptr;
        }

        bool ReadCurve(cgltf_primitive const& p, cgltf_accessor const& radius, Curve& curve)
        {
            auto pos = cgltf_find_accessor(&p, cgltf_attribute_type_position, 0);
            auto uv = cgltf_find_accessor(&p, cgltf_attribute_type_texcoord, 0);
            if (!pos || pos->type != cgltf_type_vec3 || pos->count > UINT32_MAX ||
                radius.type != cgltf_type_scalar || radius.count != pos->count ||
                (uv && (uv->type != cgltf_type_vec2 || uv->count != pos->count)))
                return false;
            size_t count = p.indices ? p.indices->count : pos->count;
            bool pairs = p.type == cgltf_primitive_type_lines, loop = p.type == cgltf_primitive_type_line_loop;
            if (count < 2 || (pairs && count % 2))
                return false;
            size_t segments = pairs ? count / 2 : count - 1 + size_t(loop);
            if (segments > UINT32_MAX / 12)
                return false;

            Vector<uint32_t> indices(GLOBAL_ALLOC);
            if (p.indices)
            {
                indices.resize(count);
                if (cgltf_accessor_unpack_indices(p.indices, indices.data(), sizeof(uint32_t), count) != count)
                    return false;
            }
            auto positions = Values(pos), radii = Values(&radius), uvs = Values(uv);
            curve.leaves.reserve(segments);
            for (size_t i = 0; i < segments; ++i)
            {
                size_t a = pairs ? 2 * i : i, b = a + 1 == count ? 0 : a + 1;
                if (p.indices)
                {
                    a = indices[a];
                    b = indices[b];
                }
                if (a >= pos->count || b >= pos->count)
                    return false;
                float3 p0 = glm::make_vec3(&positions[3 * a]), p1 = glm::make_vec3(&positions[3 * b]);
                float r0 = std::max(0.f, radii[a]), r1 = std::max(0.f, radii[b]);
                if (dot(p1 - p0, p1 - p0) <= 1e-12f || (r0 == 0 && r1 == 0))
                    continue;
                curve.leaves.push_back({p0, r0, p1, r1, uv ? uvs[2 * a] : 0.f, uv ? uvs[2 * b] : 0.f});
                curve.bounds += p0 - r0;
                curve.bounds += p0 + r0;
                curve.bounds += p1 - r1;
                curve.bounds += p1 + r1;
            }
            return true;
        }

        bool ReadMesh(cgltf_primitive const& p, Mesh& m, size_t jointCount)
        {
            auto attr = [&](cgltf_attribute_type kind) { return cgltf_find_accessor(&p, kind, 0); };
            auto pos = attr(cgltf_attribute_type_position);
            if (!pos || pos->type != cgltf_type_vec3 || !pos->count || pos->count > UINT32_MAX)
                return false;
            auto positions = Values(pos), normals = Values(attr(cgltf_attribute_type_normal)),
                 uv = Values(attr(cgltf_attribute_type_texcoord)),
                 tangents = Values(attr(cgltf_attribute_type_tangent));
            size_t n = pos->count;
            if ((!normals.empty() && normals.size() != 3 * n) || (!tangents.empty() && tangents.size() != 4 * n) ||
                (!uv.empty() && uv.size() != 2 * n))
                return false;
            if (auto lm = cgltf_find_accessor(&p, cgltf_attribute_type_texcoord, 1))
            {
                auto coords = Values(lm);
                if (coords.size() != n * 2)
                    return false;
                m.lightmapUV.resize(n);
                for (size_t i = 0; i < n; ++i)
                    m.lightmapUV[i] = glm::make_vec2(&coords[2 * i]);
            }
            m.vertices.resize(n);
            for (size_t i = 0; i < n; i++)
            {
                auto& v = m.vertices[i];
                v.position = glm::make_vec3(&positions[3 * i]);
                v.normal = normals.empty() ? float3(0) : glm::make_vec3(&normals[3 * i]);
                v.uv = uv.empty() ? float2(0) : glm::make_vec2(&uv[2 * i]);
                v.bitangentSign = tangents.empty() ? 1 : tangents[4 * i + 3];
            }
            size_t count = p.indices ? p.indices->count : n;
            auto index = [&](size_t i) { return uint32_t(p.indices ? cgltf_accessor_read_index(p.indices, i) : i); };
            for (size_t i = 2; i < count; i += p.type == cgltf_primitive_type_triangles ? 3 : 1)
            {
                uint32_t a = index(p.type == cgltf_primitive_type_triangle_fan ? 0 : i - 2), b = index(i - 1),
                         c = index(i);
                if (p.type == cgltf_primitive_type_triangle_strip && (i % 2))
                    std::swap(a, b);
                if (a >= n || b >= n || c >= n)
                    return false;
                if (a == b || b == c || c == a)
                    continue;
                m.indices.insert(m.indices.end(), {a, b, c});
                if (normals.empty())
                {
                    auto normal = cross(m.vertices[b].position - m.vertices[a].position,
                                        m.vertices[c].position - m.vertices[a].position);
                    for (auto j : {a, b, c})
                        m.vertices[j].normal += normal;
                }
            }
            for (size_t i = 0; i < n; i++)
            {
                auto& v = m.vertices[i];
                v.normal = Unit(v.normal, {0, 1, 0});
                v.tangent =
                    tangents.empty() ? Tangent(v.normal) : Unit(glm::make_vec3(&tangents[4 * i]), Tangent(v.normal));
            }
            for (size_t t = 0; t < p.targets_count; ++t)
            {
                auto& target = m.targets.emplace_back();
                auto& src = p.targets[t];
                for (size_t k = 0; k < src.attributes_count; ++k)
                {
                    auto& a = src.attributes[k];
                    auto* dst = a.type == cgltf_attribute_type_position ? &target.positions
                        : a.type == cgltf_attribute_type_normal         ? &target.normals
                        : a.type == cgltf_attribute_type_tangent        ? &target.tangents : nullptr;
                    if (!dst)
                        continue;
                    if (!dst->empty() || !a.data || a.data->type != cgltf_type_vec3 || a.data->count != n)
                        return false;
                    auto delta = Values(a.data);
                    if (delta.size() != n * 3 || !std::ranges::all_of(delta, [](float f) { return std::isfinite(f); }))
                        return false;
                    dst->resize(n);
                    for (size_t v = 0; v < n; ++v)
                        (*dst)[v] = glm::make_vec3(&delta[3 * v]);
                }
            }
            if (jointCount)
            {
                auto joints = Values(attr(cgltf_attribute_type_joints)),
                     weights = Values(attr(cgltf_attribute_type_weights));
                if (joints.size() != 4 * n || weights.size() != 4 * n || !jointCount)
                    return false;
                for (size_t i = 0; i < n; i++)
                {
                    auto w = glm::make_vec4(&weights[i * 4]);
                    float sum = 0;
                    glm::uvec4 j{};
                    for (int k = 0; k < 4; k++)
                    {
                        j[k] = uint32_t(joints[i * 4 + k]);
                        if (j[k] >= jointCount)
                            return false;
                        sum += w[k];
                    }
                    m.weights.push_back(sum > 0 ? w / sum : float4(1, 0, 0, 0));
                    m.joints.push_back(j);
                }
            }
            return !m.indices.empty();
        }
        bool HasOpaqueAlpha(Span<const unsigned char> rgba, int sourceComponents)
        {
            // stb supplies alpha 255 for grayscale and RGB sources decoded as RGBA.
            if (sourceComponents == 1 || sourceComponents == 3)
                return true;
            for (size_t alpha = 3; alpha < rgba.size(); alpha += 4)
                if (rgba[alpha] != 255)
                    return false;
            return true;
        }

        struct Images
        {
            cgltf_data& data;
            String dir;
            Map<Pair<size_t, bool>, uint32_t> cache{GLOBAL_ALLOC};
            Vector<Pair<size_t, bool>> requests{GLOBAL_ALLOC};
            GltfImportContext const* project{};
            Span<const uint8_t> Read(char const* uri, cgltf_buffer_view const* view, AssetBytes& storage) const
            {
                if (view)
                {
                    // cgltf owns the buffer (including decoded meshopt views) until all image jobs finish.
                    auto p = cgltf_buffer_view_data(view);
                    return p ? Span<const uint8_t>(p, view->size) : Span<const uint8_t>{};
                }
                if (!uri)
                    return {};
                if (std::strncmp(uri, "data:", 5) == 0)
                {
                    auto start = std::strstr(uri, ";base64,");
                    if (!start)
                        return {};
                    start += 8;
                    size_t chars = std::strlen(start);
                    if (chars == 0 || chars % 4)
                        return {};
                    size_t size = chars / 4 * 3 - (start[chars - 1] == '=') - (start[chars - 2] == '=');
                    void* p = nullptr;
                    if (cgltf_load_buffer_base64(&options, size, start, &p) != cgltf_result_success)
                        return {};
                    SharedPtr<void> buffer(
                        p, [memory = options.memory](void* ptr) { memory.free_func(memory.user_data, ptr); },
                        StlAllocator<uint8_t>{GLOBAL_ALLOC});
                    storage = AssetBytes(std::move(buffer), {static_cast<const uint8_t*>(p), size});
                }
                else
                {
                    String filename(uri);
                    filename.resize(cgltf_decode_uri(filename.data()));
                    storage = AssetBytes::Open(dir + filename);
                }
                return storage.Bytes();
            }
            cgltf_options options{};
            uint32_t Texture(cgltf_texture_view const& view, bool gamma, GSUVTransform& uv)
            {
                uv = {};
                if (!view.texture || !view.texture->image)
                    return UINT32_MAX;
                auto const& t = view.transform;
                int coord = view.has_transform && t.has_texcoord ? t.texcoord : view.texcoord;
                if (coord != 0)
                {
                    LOG(Asset, LogWarn, "Unsupported material TEXCOORD_{}; using untransformed TEXCOORD_0.", coord);
                }
                else if (view.has_transform)
                    uv = {glm::make_vec2(t.offset), glm::make_vec2(t.scale), t.rotation};
                auto key = Pair<size_t, bool>{size_t(view.texture->image - data.images), gamma};
                auto [it, inserted] = cache.emplace(key, uint32_t(requests.size()));
                if (inserted)
                    requests.push_back(key);
                return it->second;
            }
            SceneTexture Decode(size_t request) const
            {
                auto [image, gamma] = requests[request];
                auto const* im = &data.images[image];
                const char* source = im->uri && std::strncmp(im->uri, "data:", 5) != 0 ? im->uri : nullptr;
                auto label = Label(im->name && *im->name ? im->name : source, "Image", image);
                SceneTexture texture{.name = label};
                if (source && project)
                {
                    texture.sourceURI = source;
                    texture.sourceURI.resize(cgltf_decode_uri(texture.sourceURI.data()));
                    if (project->color(texture, gamma)) return texture;
                }
                LOG(Asset, LogInfo, "Decoding {} texture '{}' (image {})", gamma ? "sRGB" : "linear", label, image);
                AssetBytes storage;
                auto bytes = Read(im->uri, im->buffer_view, storage);
                bool opaque{};
                if (auto tex = DecodeColorTexture(bytes, gamma, opaque))
                {
                    if (project)
                        texture.part = Format("{}/{}", project->imageIDs[image], gamma ? "srgb" : "linear");
                    texture.image = std::move(tex);
                    texture.opaqueAlpha = opaque;
                    LOG(Asset, LogInfo, "Decoded texture '{}' ({} x {}, {} source bytes)", label,
                        texture.image->GetWidth(), texture.image->GetHeight(), bytes.size());
                    return texture;
                }
                LOG(Asset, LogWarn, "Could not decode texture '{}' (image {}, {} source bytes)", label, image,
                    bytes.size());
                return {};
            }
        };
    } // namespace

    SharedPtr<FTexture> DecodeColorTexture(Span<const unsigned char> bytes, bool gamma, bool& opaque)
    {
        if (bytes.empty() || bytes.size() > INT_MAX)
            return {};
        int w, h, components;
        UniquePtr<stbi_uc, decltype(&stbi_image_free)> pixels(
            stbi_load_from_memory(bytes.data(), int(bytes.size()), &w, &h, &components, 4), &stbi_image_free);
        if (!pixels)
            return {};
        auto tex = ConstructShared<FTexture>(GLOBAL_ALLOC, GLOBAL_ALLOC);
        tex->Initialize(gamma ? RHIResourceFormat::R8G8B8A8Srgb : RHIResourceFormat::R8G8B8A8Unorm,
                        RHITextureDimension::E2D, w, h);
        tex->bytes.assign(pixels.get(), pixels.get() + size_t(w) * h * 4);
        opaque = HasOpaqueAlpha(tex->bytes, components);
        return tex;
    }

    bool GltfDependencies(char const* path, Vector<String>& paths, String& error)
    {
        cgltf_options options{};
        GltfFiles files(options);
        cgltf_data* raw{};
        if (cgltf_parse_file(&options, path, &raw) != cgltf_result_success)
        {
            error = Format("Could not read glTF dependencies from {}.", path);
            return false;
        }
        UniquePtr<cgltf_data, decltype(&cgltf_free)> file(raw, cgltf_free);
        auto add = [&](char const* uri)
        {
            if (!uri || std::strncmp(uri, "data:", 5) == 0)
                return;
            String decoded(uri);
            decoded.resize(cgltf_decode_uri(decoded.data()));
            if (std::find(paths.begin(), paths.end(), decoded) == paths.end())
                paths.push_back(std::move(decoded));
        };
        for (size_t i = 0; i < raw->buffers_count; ++i) add(raw->buffers[i].uri);
        for (size_t i = 0; i < raw->images_count; ++i) add(raw->images[i].uri);
        for (size_t i = 0; i < raw->scenes_count; ++i)
            if (raw->scenes[i].has_foundation_environment) add(raw->scenes[i].foundation_environment.uri);
        return true;
    }

    SharedPtr<FTexture> DecodeEnvironmentMap(Span<const unsigned char> data)
    {
        if (data.empty() || data.size() > INT_MAX)
            return {};
        int w, h, channels;
        UniquePtr<float, decltype(&stbi_image_free)> img(
            stbi_loadf_from_memory(data.data(), int(data.size()), &w, &h, &channels, 4), &stbi_image_free);
        if (!img)
            return {};
        auto tex = ConstructShared<FTexture>(GLOBAL_ALLOC, GLOBAL_ALLOC);
        tex->Initialize(RHIResourceFormat::R32G32B32A32SignedFloat, RHITextureDimension::E2D, w, h);
        tex->bytes.resize(size_t(w) * h * sizeof(float4));
        std::memcpy(tex->bytes.data(), img.get(), tex->bytes.size());
        return tex;
    }
    struct GltfReader : FImportedScene
    {
        std::atomic_bool const* cancel{};
        JobSystem* workers{};
        GltfImportContext const* project{};
        bool Read(char const* path, String& error);
    };

    bool GltfReader::Read(char const* path, String& error)
    {
        cgltf_options options{};
        GltfFiles files(options);
        options.memory.alloc_func = [](void*, cgltf_size n) -> void*
        { return GLOBAL_ALLOC->Allocate(n, alignof(std::max_align_t)); };
        options.memory.free_func = [](void*, void* p)
        {
            if (p)
                GLOBAL_ALLOC->Deallocate(p);
        };
        cgltf_data* raw = nullptr;
        auto result = cgltf_parse_file(&options, path, &raw);
        UniquePtr<cgltf_data, decltype(&cgltf_free)> file(raw, &cgltf_free);
        if (result != cgltf_result_success || cgltf_load_buffers(&options, raw, path) != cgltf_result_success ||
            cgltf_validate(raw) != cgltf_result_success || !DecodeMeshoptViews(*raw))
        {
            error = Format("Could not read valid glTF scene data from {}.", path);
            return false;
        }
        auto& d = *raw;
        if (project)
        {
            bool matches = project->imageIDs.size() == d.images_count && project->primitiveIDs.size() == d.meshes_count;
            for (size_t i = 0; matches && i < d.meshes_count; ++i)
                matches = project->primitiveIDs[i].size() == d.meshes[i].primitives_count;
            if (!matches)
            {
                error = "glTF source no longer matches its catalog. Reimport the model.";
                return false;
            }
        }
        LOG(Asset, LogInfo, "Reading {} ({} meshes, {} images, {} nodes)", path, d.meshes_count, d.images_count,
            d.nodes_count);
        String filename(path);
        auto slash = filename.find_last_of("/\\");
        name = filename.substr(slash == String::npos ? 0 : slash + 1);
        Images images{d, filename.substr(0, slash == String::npos ? 0 : slash + 1)};
        images.options = options;
        images.project = project;
        materialNames.push_back("Default material");
        materials.push_back(GSMaterial{.baseColorFactor = float4(1),
                                       .roughnessFactor = 1,
                                       .ior = 1.5f,
                                       .specularFactor = 1,
                                       .specularColorFactor = float3(1)});
        for (size_t i = 0; i < d.materials_count; i++)
        {
            if (cancel && cancel->load()) { error = "Import cancelled"; return false; }
            auto const& src = d.materials[i];
            auto label = Label(src.name, "Material", i);
            auto m = materials.front();
            m.cullMode = src.double_sided ? GSCullMode::None : GSCullMode::Back;
            m.unlit = src.unlit != 0;
            if (src.alpha_mode == cgltf_alpha_mode_mask)
            {
                m.alphaMode = GSAlphaMode::Discard;
                m.alphaCutoff = std::clamp(src.alpha_cutoff, 0.f, 1.f);
            }
            else if (src.alpha_mode == cgltf_alpha_mode_blend)
                m.alphaMode = GSAlphaMode::Blended;
            auto& p = src.pbr_metallic_roughness;
            m.baseColorFactor = glm::make_vec4(p.base_color_factor);
            m.roughnessFactor = p.roughness_factor;
            m.metallicFactor = p.metallic_factor;
            m.baseColorTexture = images.Texture(p.base_color_texture, true, m.baseColorUV);
            m.metallicRoughnessTexture = images.Texture(p.metallic_roughness_texture, false, m.metallicRoughnessUV);
            if (src.has_pbr_specular_glossiness)
            {
                auto const& sg = src.pbr_specular_glossiness;
                m.baseColorFactor = glm::make_vec4(sg.diffuse_factor);
                m.roughnessFactor = 1.f - sg.glossiness_factor;
                float specular = std::max({sg.specular_factor[0], sg.specular_factor[1], sg.specular_factor[2]});
                constexpr float dielectricF0 = .04f;
                m.metallicFactor = std::clamp((specular - dielectricF0) / (1.f - dielectricF0), 0.f, 1.f);
                if (sg.diffuse_texture.texture)
                    m.baseColorTexture = images.Texture(sg.diffuse_texture, true, m.baseColorUV);
            }
            m.normalTexture = images.Texture(src.normal_texture, false, m.normalUV);
            if (src.normal_texture.texture)
                m.normalScale = src.normal_texture.scale;
            m.emissiveFactor = glm::make_vec3(src.emissive_factor) *
                (src.has_emissive_strength ? src.emissive_strength.emissive_strength : 1.f);
            m.emissiveTexture = images.Texture(src.emissive_texture, true, m.emissiveUV);
            if (src.has_transmission)
            {
                m.transmissionFactor = src.transmission.transmission_factor;
                m.transmissionTexture = images.Texture(src.transmission.transmission_texture, false, m.transmissionUV);
            }
            if (src.has_ior)
                m.ior = src.ior.ior;
            if (src.has_specular)
            {
                m.specularTexture = images.Texture(src.specular.specular_texture, false, m.specularUV);
                m.specularColorTexture = images.Texture(src.specular.specular_color_texture, true, m.specularColorUV);
                m.specularFactor = src.specular.specular_factor;
                m.specularColorFactor = glm::make_vec3(src.specular.specular_color_factor);
            }
            if (src.has_sheen)
            {
                m.sheenColorTexture = images.Texture(src.sheen.sheen_color_texture, true, m.sheenColorUV);
                m.sheenRoughnessTexture = images.Texture(src.sheen.sheen_roughness_texture, false, m.sheenRoughnessUV);
                m.sheenColorFactor = glm::make_vec3(src.sheen.sheen_color_factor);
                m.sheenRoughnessFactor = std::clamp(src.sheen.sheen_roughness_factor, 0.f, 1.f);
            }
            if (src.has_anisotropy)
            {
                auto const& a = src.anisotropy;
                m.anisotropyStrength = std::clamp(a.anisotropy_strength, 0.f, 1.f);
                m.anisotropyRotation = a.anisotropy_rotation;
                m.anisotropyTexture = images.Texture(a.anisotropy_texture, false, m.anisotropyUV);
            }
            if (src.has_clearcoat)
            {
                m.clearcoatTexture = images.Texture(src.clearcoat.clearcoat_texture, false, m.clearcoatUV);
                m.clearcoatRoughnessTexture =
                    images.Texture(src.clearcoat.clearcoat_roughness_texture, false, m.clearcoatRoughnessUV);
                m.clearcoatFactor = std::clamp(src.clearcoat.clearcoat_factor, 0.f, 1.f);
                m.clearcoatRoughnessFactor = std::clamp(src.clearcoat.clearcoat_roughness_factor, 0.f, 1.f);
            }
            if (src.has_subsurface)
            {
                auto const& s = src.subsurface;
                if (s.subsurface_profile && std::strcmp(s.subsurface_profile, "burley") != 0)
                {
                    error = Format("{} uses unsupported subsurface profile '{}'.", label, s.subsurface_profile);
                    return false;
                }
                m.subsurfaceFactor = std::clamp(s.subsurface_weight, 0.f, 1.f);
                m.subsurfaceRadius = glm::make_vec3(s.subsurface_radius);
                m.subsurfaceScale = s.subsurface_scale;
            }
            auto const& fm = src.foundation_materials;
            if (fm.has_shader_block && fm.shader_block == cgltf_foundation_material_shader_block_invalid)
            {
                error = Format("{} uses an unsupported Foundation shader block.", label);
                return false;
            }
            if (fm.shader_block == cgltf_foundation_material_shader_block_hair)
            {
                if (fm.hair_model != cgltf_foundation_material_hair_model_chiang)
                {
                    error = Format("{} uses an unsupported hair model. Only Chiang hair is supported.", label);
                    return false;
                }
                m.shaderBlockID = 1;
                if (fm.has_ior)
                    m.ior = fm.ior;
                if (fm.has_hair_alpha)
                    m.hairAlpha = fm.hair_alpha;
                if (fm.has_hair_beta_m)
                    m.hairBetaM = fm.hair_beta_m;
                if (fm.has_hair_beta_n)
                    m.hairBetaN = fm.hair_beta_n;
            }
            materialNames.push_back(std::move(label));
            materials.push_back(m);
        }
        Vector<SceneTexture> decoded(images.requests.size(), GLOBAL_ALLOC);
        ForEachImportItem(workers, "Decode glTF texture", decoded.size(), cancel,
                          [&](size_t i) { decoded[i] = images.Decode(i); });
        if (cancel && cancel->load()) { error = "Import cancelled"; return false; }
        // Resolve material references in first-use order, skipping unreadable images.
        Vector<uint32_t> indices(decoded.size(), UINT32_MAX, GLOBAL_ALLOC);
        textures.reserve(decoded.size());
        for (size_t i = 0; i < decoded.size(); ++i)
            if (decoded[i].image)
            {
                indices[i] = uint32_t(textures.size());
                textures.push_back(std::move(decoded[i]));
            }
        for (auto& material : materials)
            RemapTextures(material, [&](uint32_t i) { return indices[i]; });
        nodes.resize(d.nodes_count);
        for (size_t i = 0; i < d.nodes_count; i++)
        {
            auto& src = d.nodes[i];
            auto& n = nodes[i];
            n.name = Label(src.name         ? src.name
                               : src.camera ? src.camera->name
                                            : nullptr,
                           src.camera ? "Camera" : "Node", i);
            if (project && src.name)
                n.sourceName = src.name;
            n.parent = src.parent ? int(src.parent - d.nodes) : -1;
            if (src.has_matrix)
                n.rest = Transform::FromMatrix(glm::make_mat4(src.matrix));
            else
            {
                if (src.has_translation)
                    n.rest.position = glm::make_vec3(src.translation);
                if (src.has_rotation)
                    n.rest.rotation = quat(src.rotation[0], src.rotation[1], src.rotation[2], src.rotation[3]);
                if (src.has_scale)
                    n.rest.scale = glm::make_vec3(src.scale);
            }
        }
        auto* active = d.scene ? d.scene : (d.scenes_count ? d.scenes : nullptr);
        Vector<uint8_t> visible(d.nodes_count, 0, GLOBAL_ALLOC);
        auto visit = [&](auto&& self, cgltf_node* n, bool show) -> void
        {
            size_t i = n - d.nodes;
            if (visible[i])
                return;
            visible[i] = show ? 2 : 1;
            order.push_back(int(i));
            for (size_t j = 0; j < n->children_count; j++)
                self(self, n->children[j], show);
        };
        if (active)
            for (size_t i = 0; i < active->nodes_count; i++)
                visit(visit, active->nodes[i], true);
        for (size_t i = 0; i < d.nodes_count; i++)
            if (!d.nodes[i].parent)
                visit(visit, &d.nodes[i], !active);
        if (d.has_foundation_color_management)
        {
            auto const& color = d.foundation_color_management;
            if (color.has_post_exposure)
                exposure = color.post_exposure;
            if (color.sdr)
            {
                sdrView = color.sdr;
            }
        }
        if (active && active->has_foundation_environment)
        {
            auto& e = active->foundation_environment;
            environmentPower = e.strength;
            environmentAzimuth = e.azimuth_offset;
            if (e.type == cgltf_foundation_environment_type_color)
                environment = glm::make_vec3(e.color);
            else if (e.type == cgltf_foundation_environment_type_hdri)
            {
                bool resolved = false;
                if (project && e.uri && std::strncmp(e.uri, "data:", 5) != 0)
                {
                    String uri(e.uri);
                    uri.resize(cgltf_decode_uri(uri.data()));
                    resolved = project->environment(uri, environmentMap);
                }
                if (!resolved)
                {
                    AssetBytes storage;
                    environmentMap = DecodeEnvironmentMap(images.Read(e.uri, e.buffer_view, storage));
                }
            }
        }
        for (size_t i = 0; i < d.skins_count; i++)
        {
            auto& s = d.skins[i];
            auto& skin = skins.emplace_back();
            if (s.skeleton)
                skin.root = int(s.skeleton - d.nodes);
            auto matrices = Values(s.inverse_bind_matrices);
            for (size_t j = 0; j < s.joints_count; j++)
            {
                int node = int(s.joints[j] - d.nodes);
                skin.joints.push_back(node);
                nodes[node].joint = true;
                skin.inverseBind.push_back(matrices.size() >= 16 * (j + 1) ? glm::make_mat4(&matrices[j * 16])
                                                                           : mat4(1));
            }
        }
        // Meshes with no node still belong to the project catalog. Give them private template
        // nodes outside every scene so they can be placed on their own.
        Vector<cgltf_mesh*> unplaced(GLOBAL_ALLOC);
        if (project)
        {
            Vector<uint8_t> placed(d.meshes_count, 0, GLOBAL_ALLOC);
            for (size_t i = 0; i < d.nodes_count; ++i)
                if (auto* mesh = d.nodes[i].mesh)
                    placed[mesh - d.meshes] = 1;
            for (size_t i = 0; i < d.meshes_count; ++i)
                if (!placed[i])
                {
                    unplaced.push_back(&d.meshes[i]);
                    order.push_back(int(nodes.size()));
                    nodes.emplace_back().name = Label(d.meshes[i].name, "Mesh", i);
                }
        }
        using PrimitiveKey = Tuple<size_t, size_t, size_t>;
        Map<PrimitiveKey, uint32_t> primitives(GLOBAL_ALLOC);
        Map<size_t, size_t> grids(GLOBAL_ALLOC);
        for (int i : order)
        {
            if (cancel && cancel->load()) { error = "Import cancelled"; return false; }
            if (!project && visible[i] != 2)
                continue;
            cgltf_node standalone{};
            if (size_t(i) >= d.nodes_count)
                standalone.mesh = unplaced[size_t(i) - d.nodes_count];
            auto& src = standalone.mesh ? standalone : d.nodes[i];
            if (src.has_foundation_volume && !ReadVolume(src.foundation_volume, i, *this, grids, d))
            {
                error = Format("Invalid EXT_foundation_volumes density or parameters on node {}.", i);
                return false;
            }
            if (src.camera && (src.camera->type == cgltf_camera_type_perspective ||
                               src.camera->type == cgltf_camera_type_orthographic))
            {
                auto const& c = *src.camera;
                SceneCamera camera{.node = i};
                if (c.type == cgltf_camera_type_orthographic)
                {
                    auto const& ortho = c.data.orthographic;
                    camera.fov = radians(60.f);
                    camera.nearClip = ortho.znear;
                    camera.farClip = ortho.zfar;
                    camera.projection = int(CameraProjection::Orthographic);
                    camera.orthoHalfSize = {ortho.xmag, ortho.ymag};
                }
                else
                {
                    camera.fov = c.data.perspective.yfov;
                    camera.nearClip = c.data.perspective.znear;
                    camera.farClip = c.data.perspective.zfar;
                    switch (c.lens.projection)
                    {
                    case cgltf_lens_perspective: break;
                    case cgltf_lens_equirectangular: camera.projection = int(CameraProjection::Panoramic); break;
                    case cgltf_lens_panini: camera.projection = int(CameraProjection::Panini); break;
                    case cgltf_lens_equidistant: camera.projection = int(CameraProjection::Fisheye); break;
                    case cgltf_lens_equisolid: camera.projection = int(CameraProjection::FisheyeEquisolid); break;
                    default:
                        error = Format("Unsupported EXT_camera_lens projection on node {}.", i);
                        return false;
                    }
                }
                if (c.has_lens)
                    camera.lens = {.dof = c.lens.fstop > 0, .sensor = c.lens.sensor_size,
                                   .fstop = c.lens.fstop > 0 ? c.lens.fstop : camera.lens.fstop,
                                   .focus = c.lens.focus_distance, .blades = c.lens.aperture_blades,
                                   .bladeRotation = c.lens.aperture_rotation, .apertureRatio = c.lens.aperture_ratio};
                cameras.push_back(camera);
            }
            if (src.light)
            {
                auto& l = *src.light;
                uint32_t type = l.type == cgltf_light_type_directional ? kGSLightTypeDirectional
                    : l.type == cgltf_light_type_spot                  ? kGSLightTypeSpot
                                                                       : kGSLightTypePoint;
                lights.push_back(
                    {i,
                     GSLight{
                         .flags = type |
                             (l.use_shadow || !l.has_foundation_lights ? to_integer(GSLightFlagsBits::UseShadow) : 0u),
                         .color = glm::make_vec3(l.color),
                         .power = l.intensity / 683.f,
                         .params = {type == kGSLightTypeDirectional ? l.angular_diameter : l.radius,
                                    std::cos(l.spot_inner_cone_angle), std::cos(l.spot_outer_cone_angle), 0}}});
            }
            if (src.light_area)
            {
                auto const& l = *src.light_area;
                bool disk = l.type == cgltf_light_area_type_disk;
                float halfHeight = l.size * .5f, halfWidth = halfHeight * (disk ? 1.f : l.rect_aspect);
                lights.push_back({i,
                                  GSLight{.flags = (disk ? kGSLightTypeDisk : kGSLightTypeRect) |
                                              to_integer(GSLightFlagsBits::UseShadow),
                                          .color = glm::make_vec3(l.color),
                                          .power = l.intensity,
                                          .params = {halfWidth, halfHeight, 0, 0}}});
            }
            if (!src.mesh)
                continue;
            auto count = src.mesh->primitives_count ? src.mesh->primitives[0].targets_count : 0;
            auto weights = src.weights ? src.weights : src.mesh->weights;
            Set<String> names(GLOBAL_ALLOC);
            for (size_t t = 0; t < count; ++t)
            {
                auto label = Label(t < src.mesh->target_names_count ? src.mesh->target_names[t] : nullptr, "Key", t);
                auto unique = label;
                for (size_t suffix = 2; !names.insert(unique).second; ++suffix)
                    unique = Format("{} ({})", label, suffix);
                float w = weights ? weights[t] : 0;
                if (!std::isfinite(w))
                {
                    error = "Invalid shape key weight.";
                    return false;
                }
                nodes[i].shapeKeys.push_back({std::move(unique), w, w, w});
            }
            for (size_t j = 0; j < src.mesh->primitives_count; j++)
            {
                auto& p = src.mesh->primitives[j];
                auto jointCount = src.skin ? src.skin->joints_count : 0;
                PrimitiveKey key{size_t(src.mesh - d.meshes), j, jointCount};
                auto radius = CurveRadius(p);
                MeshInstance instance{.node = i,
                                      .material = p.material ? int(p.material - d.materials) + 1 : 0,
                                      .skin = src.skin && !radius ? int(src.skin - d.skins) : -1};
                if (auto found = primitives.find(key); found != primitives.end())
                {
                    instance.mesh = found->second;
                    instances.push_back(instance);
                    continue;
                }
                Mesh m;
                if (radius)
                {
                    LOG(Asset, LogInfo, "Reading curve '{}' (mesh {}, primitive {})", nodes[i].name,
                        src.mesh - d.meshes, j);
                    auto curve = ConstructShared<Curve>(GLOBAL_ALLOC);
                    if (!ReadCurve(p, *radius, *curve))
                    {
                        error = Format("Invalid curve geometry on {}.", nodes[i].name);
                        return false;
                    }
                    if (curve->leaves.empty())
                        continue;
                    m.curve = std::move(curve);
                }
                else
                {
                    if (p.type < cgltf_primitive_type_triangles || p.type > cgltf_primitive_type_triangle_fan)
                        continue;
                    LOG(Asset, LogInfo, "Reading triangle geometry '{}' (mesh {}, primitive {})", nodes[i].name,
                        src.mesh - d.meshes, j);
                    if (!ReadMesh(p, m, jointCount))
                    {
                        error = Format("Invalid triangle mesh or skin on {}.", nodes[i].name);
                        return false;
                    }
                }
                instance.mesh = uint32_t(meshes.size());
                if (project)
                    m.importPart = Format("{}/{}", project->primitiveIDs[src.mesh - d.meshes][j], jointCount);
                primitives.emplace(key, instance.mesh);
                meshes.push_back(std::move(m));
                instances.push_back(instance);
            }
        }
        for (size_t i = 0; i < d.animations_count; i++)
        {
            auto& a = d.animations[i];
            Clip c{.name = Label(a.name, "Clip", i), .start = FLT_MAX, .end = -FLT_MAX};
            for (size_t j = 0; j < a.channels_count; j++)
            {
                auto& src = a.channels[j];
                if (!src.target_node)
                    continue;
                auto& s = *src.sampler;
                Channel ch{.node = int(src.target_node - d.nodes)};
                ch.path = src.target_path == cgltf_animation_path_type_weights ? ChannelPath::Weights
                    : src.target_path == cgltf_animation_path_type_rotation ? ChannelPath::Rotation
                    : src.target_path == cgltf_animation_path_type_scale        ? ChannelPath::Scale
                                                                                : ChannelPath::Translation;
                ch.interpolation = s.interpolation == cgltf_interpolation_type_cubic_spline ? Interpolation::Cubic
                    : s.interpolation == cgltf_interpolation_type_step                      ? Interpolation::Step
                                                                                            : Interpolation::Linear;
                auto keys = ConstructShared<ChannelKeys>(GLOBAL_ALLOC);
                keys->times = Values(s.input);
                auto vv = Values(s.output);
                size_t stride = ch.path == ChannelPath::Weights ? nodes[ch.node].shapeKeys.size()
                    : ch.path == ChannelPath::Rotation ? 4 : 3;
                if (!stride && ch.path == ChannelPath::Weights)
                    continue; // Node outside the imported scene.
                auto count = keys->times.size() * (ch.interpolation == Interpolation::Cubic ? 3 : 1);
                if (keys->times.empty() || vv.size() % stride || vv.size() / stride != count ||
                    !std::ranges::all_of(vv, [](float v) { return std::isfinite(v); }))
                {
                    error = Format("Invalid channel data in {}.", c.name);
                    return false;
                }
                size_t blocks = (stride + 3) / 4;
                keys->values.resize(count * blocks, float4(0));
                for (size_t k = 0; k < count; ++k)
                    for (size_t v = 0; v < stride; ++v)
                        keys->values[k * blocks + v / 4][v % 4] = vv[k * stride + v];
                c.start = std::min(c.start, keys->times.front());
                c.end = std::max(c.end, keys->times.back());
                ch.keys = std::move(keys);
                c.channels.push_back(std::move(ch));
            }
            if (c.channels.empty())
                c.start = c.end = 0;
            clips.push_back(std::move(c));
        }
        if (d.has_foundation_animation)
            for (size_t i = 0; i < d.foundation_animation.tracks_count; i++)
            {
                auto& src = d.foundation_animation.tracks[i];
                Track tr{.name = Label(src.name, "Track", i), .mute = bool(src.mute)};
                for (size_t j = 0; j < src.strips_count; j++)
                {
                    auto& s = src.strips[j];
                    if (!s.animation)
                        continue;
                    int clip = int(s.animation - d.animations);
                    float end = s.clip_end == 0 ? clips[clip].end : s.clip_end;
                    if (s.time_scale <= 0 || end <= s.clip_start || s.strip_end < s.strip_start)
                        continue;
                    tr.strips.push_back({clip, s.strip_start, s.strip_end, s.clip_start, end, s.time_scale,
                                         std::clamp(s.influence, 0.f, 1.f), bool(s.cyclic)});
                }
                tracks.push_back(std::move(tr));
            }
        return true;
    }
    bool ImportGltf(char const* path, FImportedScene& out, String& error, std::atomic_bool const* cancel,
                    JobSystem* workers, GltfImportContext const* project)
    {
        GltfReader incoming;
        incoming.cancel = cancel;
        incoming.workers = workers;
        incoming.project = project;
        if (!incoming.Read(path, error))
            return false;
        out = std::move(incoming);
        return true;
    }
}
