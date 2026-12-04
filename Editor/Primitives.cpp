#include "Workspace.hpp"
#include <algorithm>
#include <cmath>
#include <glm/gtc/constants.hpp>

namespace Editor
{
    namespace
    {
        void AddFace(Asset::Mesh& mesh, float3 center, float3 normal, float3 tangent)
        {
            auto first = uint32_t(mesh.vertices.size());
            float3 bitangent = cross(normal, tangent);
            for (float2 uv : {float2(0, 0), float2(1, 0), float2(0, 1), float2(1, 1)})
                mesh.vertices.push_back({center + (uv.x - .5f) * tangent + (uv.y - .5f) * bitangent,
                                         normal, tangent, 1.f, uv});
            mesh.indices.insert(mesh.indices.end(), {first, first + 1, first + 2, first + 2, first + 1, first + 3});
        }

        void MakeCube(Asset::Mesh& mesh)
        {
            for (int axis = 0; axis < 3; ++axis)
            {
                float3 tangent(0);
                tangent[(axis + 1) % 3] = 1;
                for (float sign : {-1.f, 1.f})
                {
                    float3 normal(0);
                    normal[axis] = sign;
                    AddFace(mesh, normal * .5f, normal, tangent);
                }
            }
        }

        void UseFaceNormals(Asset::Mesh& mesh)
        {
            Vector<FVertex> flat(GLOBAL_ALLOC);
            flat.reserve(mesh.indices.size());
            for (size_t i = 0; i < mesh.indices.size(); i += 3)
            {
                auto const& a = mesh.vertices[mesh.indices[i]];
                auto const& b = mesh.vertices[mesh.indices[i + 1]];
                auto const& c = mesh.vertices[mesh.indices[i + 2]];
                float3 ab = b.position - a.position, ac = c.position - a.position;
                float3 normal = normalize(cross(ab, ac));
                float3 tangent = normalize(ab * (c.uv.y - a.uv.y) - ac * (b.uv.y - a.uv.y));
                for (size_t j = i; j < i + 3; ++j)
                {
                    auto& vertex = flat.emplace_back(mesh.vertices[mesh.indices[j]]);
                    vertex.normal = normal;
                    vertex.tangent = tangent;
                    mesh.indices[j] = uint32_t(j);
                }
            }
            mesh.vertices = std::move(flat);
        }

        void MakeUVSphere(Asset::Mesh& mesh, UVSphereSettings const& settings)
        {
            uint32_t rings = std::clamp(settings.rings, settings.minRings, settings.maxRings);
            uint32_t segments = std::clamp(settings.segments, settings.minSegments, settings.maxSegments);
            uint32_t stride = segments + 1;
            mesh.vertices.reserve((rings - 1) * stride + 2 * segments);
            mesh.indices.reserve(6 * segments * (rings - 1));
            auto vertex = [&](float u, float v, float radius, float y)
            {
                // Close the UV seam with identical positions and tangent frames at u = 0 and 1.
                float longitude = u == 1.f ? 0.f : glm::two_pi<float>() * u;
                float x = std::cos(longitude), z = std::sin(longitude);
                float3 normal(radius * x, y, radius * z);
                mesh.vertices.push_back({.5f * normal, normal, {-z, 0, x}, 1.f, {u, v}});
            };
            for (uint32_t r = 1; r < rings; ++r)
            {
                float v = float(r) / rings, latitude = glm::pi<float>() * v;
                float radius = std::sin(latitude), y = std::cos(latitude);
                for (uint32_t s = 0; s <= segments; ++s)
                    vertex(float(s) / segments, v, radius, y);
            }
            for (uint32_t r = 0; r + 2 < rings; ++r)
                for (uint32_t s = 0; s < segments; ++s)
                {
                    uint32_t a = r * stride + s, b = a + stride;
                    mesh.indices.insert(mesh.indices.end(), {a, a + 1, b, a + 1, b + 1, b});
                }
            // One pole vertex per wedge keeps its UV centered without degenerate cap triangles.
            uint32_t last = (rings - 2) * stride;
            for (uint32_t s = 0; s < segments; ++s)
            {
                uint32_t pole = uint32_t(mesh.vertices.size());
                float u = (float(s) + .5f) / segments;
                vertex(u, 0, 0, 1);
                vertex(u, 1, 0, -1);
                mesh.indices.insert(mesh.indices.end(), {pole, s + 1, s, last + s, last + s + 1, pole + 1});
            }
            if (!settings.smoothNormals)
                UseFaceNormals(mesh);
        }
    } // namespace

    void Workspace::RequestPrimitive(PrimitiveType type)
    {
        static constexpr char const* names[] = {"Cube", "Plane", "UV Sphere", "Uniform Volume"};
        auto load = ConstructUnique<AssetLoad>(GLOBAL_ALLOC, AssetLoad::Kind::Primitive, names[int(type)]);
        load->document = documentGeneration;
        load->targetNode = selection.PrimaryNode();
        if (load->targetNode >= 0) load->targetID = scene->nodes[load->targetNode].documentID;
        load->primitive = type;
        if (type == PrimitiveType::UVSphere)
            sphereDraft = std::move(load);
        else
            StartLoad(std::move(load));
    }

    void AssetLoad::GeneratePrimitive()
    {
        data.nodes.push_back({.name = path});
        data.order.push_back(0);
        if (primitive == PrimitiveType::UniformVolume)
        {
            auto density = ConstructShared<FTexture>(GLOBAL_ALLOC, GLOBAL_ALLOC);
            density->Initialize(RHIResourceFormat::R8Unorm, RHITextureDimension::E3D, 1, 1, 1);
            density->bytes.assign(1, 255);
            auto& volume = data.volumes.emplace_back();
            volume.density = std::move(density);
            volume.bakedGrid = "Uniform";
            volume.medium.boundsMin = float3(-.5f);
            volume.medium.boundsMax = float3(.5f);
            return;
        }

        auto mesh = ConstructShared<Asset::Mesh>(GLOBAL_ALLOC);
        if (primitive == PrimitiveType::Cube)
            MakeCube(*mesh);
        else if (primitive == PrimitiveType::Plane)
            AddFace(*mesh, float3(0), {0, 1, 0}, {1, 0, 0});
        else
            MakeUVSphere(*mesh, sphere);
        data.meshes.push_back({.source = std::move(mesh)});
        data.materialNames.push_back(Format("{} material", path));
        data.materials.push_back(GSMaterial{.baseColorFactor = {.8f, .8f, .8f, 1},
                                            .roughnessFactor = .5f,
                                            .ior = 1.5f,
                                            .specularFactor = 1,
                                            .specularColorFactor = float3(1)});
        data.instances.push_back({.node = 0, .material = 0, .mesh = 0});
    }
} // namespace Editor
