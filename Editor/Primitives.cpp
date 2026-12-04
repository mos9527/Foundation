#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <glm/gtc/constants.hpp>
#include "AssetLoad.hpp"
#include "Behaviour.hpp"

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
        void MakeMarbleCourse(SceneData& data)
        {
            auto node = [&](char const* name, char const* tag, float3 position, float3 scale = float3(1))
            {
                int i = int(data.nodes.size());
                data.nodes.push_back({.name = name, .parent = 0, .rest = {.position = position, .scale = scale}, .tag = tag});
                data.order.push_back(i);
                return i;
            };
            auto material = [&](char const* name, float3 color)
            {
                data.materialNames.push_back(name);
                data.materials.push_back({.baseColorFactor = float4(color, 1), .roughnessFactor = .5f,
                                          .ior = 1.5f, .specularFactor = 1, .specularColorFactor = float3(1)});
                return int(data.materials.size()) - 1;
            };
            auto cube = ConstructShared<Asset::Mesh>(GLOBAL_ALLOC);
            MakeCube(*cube);
            int ground = node("Board", "marble.solid", {0, -.25f, 0}, {12, .5f, 10});
            data.meshes.push_back({.source = cube, .node = ground});
            data.instances.push_back({.node = ground, .material = material("Board", {.17f, .22f, .30f}), .mesh = 0});
            int rail = material("Bumpers", {.65f, .42f, .21f});
            auto wall = [&](char const* name, float x, float z, float width, float depth)
            {
                int i = node(name, "marble.solid", {x, .35f, z}, {width, .7f, depth});
                data.instances.push_back({.node = i, .material = rail, .mesh = 0});
            };
            wall("North rail", 0, -5, 12, .25f);
            wall("South rail", 0, 5, 12, .25f);
            wall("West rail", -6, 0, .25f, 10);
            wall("East rail", 6, 0, .25f, 10);
            wall("Center bumper", 0, 1.6f, .45f, 6.8f);
            int goal = node("Finish pad", "marble.goal", {4, -.08f, 3}, {2, .2f, 2});
            data.instances.push_back({.node = goal, .material = material("Finish", {.06f, .80f, .28f}), .mesh = 0});
            auto sphere = ConstructShared<Asset::Mesh>(GLOBAL_ALLOC);
            MakeUVSphere(*sphere, {});
            int ball = node("Marble", "marble.player", {-4, .65f, 3}, float3(.9f));
            data.meshes.push_back({.source = sphere, .node = ball});
            data.instances.push_back({.node = ball, .material = material("Marble", {.92f, .21f, .06f}), .mesh = 1});
            int camera = node("Course camera", "", {0, 13, 8});
            data.nodes[camera].rest.rotation = glm::quatLookAt(normalize(-data.nodes[camera].rest.position), float3(0, 1, 0));
            data.cameras.push_back({.node = camera, .fov = radians(52.f), .nearClip = .05f,
                                    .projection = int(CameraProjection::Orthographic), .orthoHalfSize = {7, 5.5f}, .farClip = 100});
            int sun = node("Course sun", "", {0, 5, 0});
            data.nodes[sun].rest.rotation = glm::quatLookAt(normalize(float3(.4f, -1, -.6f)), float3(0, 1, 0));
            data.lights.push_back({sun, {.flags = kGSLightTypeDirectional | to_integer(GSLightFlagsBits::UseShadow),
                                         .color = {1, .94f, .85f}, .power = 3}});
        }
    } // namespace

    void AssetLoad::GeneratePrimitive()
    {
        data.nodes.push_back({.name = path});
        data.order.push_back(0);
        if (primitive == PrimitiveType::MarbleCourse)
        {
            MakeMarbleCourse(data);
            // Allocate local identities so references survive append into a populated scene.
            for (int i : data.order)
                data.nodes[i].documentID = uint64_t(i) + 1;
            int marble = data.meshes[1].node, goal = -1;
            auto attach = [&](int owner, ScriptComponent c)
            {
                c.owner = data.nodes[owner].documentID;
                data.components.push_back(std::move(c));
            };
            for (int i : data.order)
            {
                auto& node = data.nodes[i];
                if (node.tag == "marble.solid")
                    attach(i, PhysicsComponent("BoxCollider"));
                else if (node.tag == "marble.player")
                {
                    attach(i, PhysicsComponent("SphereCollider"));
                    attach(i, PhysicsComponent("RigidBody"));
                }
                else if (node.tag == "marble.goal")
                {
                    goal = i;
                    auto collider = PhysicsComponent("BoxCollider");
                    collider.fields[0].boolean = true;
                    std::ranges::find(collider.fields, "height", &ScriptField::name)->number = 4;
                    attach(i, std::move(collider));
                }
                node.tag.clear();
            }
            auto addScript = [&](int owner, char const* name)
            {
                auto file = std::filesystem::u8path(SDL_GetBasePath()) / "Data/Editor/Packages/Marble" / name;
                std::ifstream in(file, std::ios::binary);
                if (!in)
                {
                    error = Format("Cannot read Marble template {}.", name);
                    return false;
                }
                String source{std::istreambuf_iterator<char>(in), {}};
                ScriptComponent c;
                if (library)
                {
                    ProjectAsset asset;
                    if (!library->InstallScript(name, source, asset, error) ||
                        !MakeBehaviour(*library, asset.id, c, error))
                        return false;
                }
                else
                {
                    if (!DescribeBehaviour(name, source, c, error))
                        return false;
                    c.scriptSource = std::move(source);
                }
                auto binding = std::ranges::find(c.fields, "marble", &ScriptField::name);
                if (binding != c.fields.end() && binding->type == ScriptFieldType::Node)
                    binding->target = data.nodes[marble].documentID;
                attach(owner, std::move(c));
                return true;
            };
            if (!addScript(0, "MarbleController.lua") || !addScript(goal, "FinishZone.lua"))
                return;
            foundationScene = true;
            return;
        }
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
