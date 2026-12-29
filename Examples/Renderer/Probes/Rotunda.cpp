#define SDL_MAIN_HANDLED
#define FOUNDATION_EXAMPLES_IMPLEMENTATION
#include "Example.hpp"

namespace ProbeExample
{
    // Revolve a counterclockwise (radius, height) profile about Y. Smooth
    // shallow bends on the dome while retaining sharp edges on the steps.
    static FImportedMesh Revolve(std::initializer_list<float2> profile, uint32_t sides = 64)
    {
        FImportedMesh mesh(GLOBAL_ALLOC);
        mesh.lods.emplace_back(GLOBAL_ALLOC);
        auto& indices = mesh.lods[0].indices;
        for (auto a = profile.begin(); a + 1 != profile.end(); ++a)
        {
            auto b = a + 1;
            auto d = normalize(*b - *a);
            auto smooth = [d](float2 next)
            {
                auto n = normalize(next);
                return dot(d, n) > .9f ? normalize(d + n) : d;
            };
            float2 start = a == profile.begin() ? d : smooth(*a - a[-1]);
            float2 end = b + 1 == profile.end() ? d : smooth(b[1] - *b);
            uint32_t first = uint32_t(mesh.vertices.size());
            for (uint32_t i = 0; i < sides; ++i)
            {
                float angle = two_pi<float>() * i / sides;
                float3 radial{cos(angle), 0, sin(angle)};
                auto vertex = [&](float2 p, float2 slope)
                {
                    mesh.vertices.push_back({.position = p.x * radial + float3(0, p.y, 0),
                                             .normal = slope.y * radial - float3(0, slope.x, 0),
                                             .tangent = {-radial.z, 0, radial.x},
                                             .bitangentSign = -1});
                };
                vertex(*a, start);
                vertex(*b, end);
                uint32_t j = first + 2 * i, k = first + 2 * ((i + 1) % sides);
                if (a->x > 0)
                    indices.insert(indices.end(), {j, j + 1, k});
                if (b->x > 0)
                    indices.insert(indices.end(), {k, j + 1, k + 1});
            }
        }
        return mesh;
    }

    void DemoScene::BuildRotunda()
    {
        grid = {{-7.2f, -1.05f, -7.2f}, {7.2f, 9.75f, 7.2f}, {13, 10, 13}};
        enum
        {
            Receiver,
            Stone,
            Copper,
            Brass,
            Lamp,
            MaterialCount
        };
        materials.resize(MaterialCount);
        materials[Receiver] = {.baseColorFactor = {.28f, .57f, .81f, 1}, .roughnessFactor = .7f, .ior = 1.5f};
        materials[Stone] = {.baseColorFactor = {.78f, .64f, .46f, 1}, .roughnessFactor = .82f, .ior = 1.5f};
        materials[Copper] = {.baseColorFactor = {.025f, .21f, .21f, 1}, .roughnessFactor = .5f, .ior = 1.5f};
        materials[Brass] = {
            .baseColorFactor = {.75f, .32f, .065f, 1}, .metallicFactor = .45f, .roughnessFactor = .38f, .ior = 1.5f};
        materials[Lamp] = {
            .baseColorFactor = {1, .7f, .3f, 1}, .emissiveFactor = {10, 3, .55f}, .roughnessFactor = 1, .ior = 1.5f};

        auto turn = [&](uint32_t material, std::initializer_list<float2> profile)
        {
            auto mesh = Upload(gpu, Revolve(profile));
            instances.push_back({.materialIndex = material, .resourceIndex = mesh.index});
        };
        // A finite stepped plinth leaves empty cells beyond the last riser.
        turn(Stone,
             {{0, -.22f},
              {4.1f, -.22f},
              {4.1f, 0},
              {3.8f, 0},
              {3.8f, .15f},
              {3.48f, .15f},
              {3.48f, .3f},
              {3.16f, .3f},
              {3.16f, .45f},
              {0, .45f}});
        auto column = Upload(gpu,
                             Revolve({{0, .45f},
                                      {.36f, .45f},
                                      {.36f, .61f},
                                      {.27f, .68f},
                                      {.27f, .76f},
                                      {.22f, .8f},
                                      {.18f, 3.06f},
                                      {.25f, 3.09f},
                                      {.25f, 3.19f},
                                      {.36f, 3.32f},
                                      {.36f, 3.45f},
                                      {0, 3.45f}},
                                     24));
        for (int i = 0; i < 8; ++i)
        {
            // Leave the X diameter open for the receiver to pass through.
            float a = (i + .5f) * two_pi<float>() / 8;
            instances.push_back({.transform = {2.4f * cos(a), 0, 2.4f * sin(a)},
                                 .materialIndex = Stone,
                                 .resourceIndex = column.index});
        }

        turn(Stone,
             {{1.97f, 3.45f},
              {2.84f, 3.45f},
              {2.84f, 3.57f},
              {2.71f, 3.62f},
              {2.71f, 3.87f},
              {2.96f, 3.99f},
              {2.96f, 4.08f},
              {1.97f, 4.08f},
              {1.97f, 3.45f}});
        turn(Brass, {{2.7f, 3.69f}, {2.74f, 3.69f}, {2.74f, 3.79f}, {2.7f, 3.79f}, {2.7f, 3.69f}});
        // The dome is hollow. Light enters from both the oculus and the open sides.
        turn(Copper,
             {{2.4f, 4.08f},
              {2.69f, 4.08f},
              {2.65f, 4.38f},
              {2.51f, 4.72f},
              {2.28f, 5.04f},
              {1.95f, 5.34f},
              {1.56f, 5.57f},
              {1.12f, 5.75f},
              {.62f, 5.87f},
              {.62f, 5.62f},
              {1.12f, 5.49f},
              {1.75f, 5.19f},
              {2.22f, 4.68f},
              {2.4f, 4.08f}});
        turn(Brass, {{.54f, 5.8f}, {.75f, 5.8f}, {.75f, 5.98f}, {.54f, 5.98f}, {.54f, 5.8f}});
        turn(Lamp, {{1.96f, 3.52f}, {1.97f, 3.52f}, {1.97f, 3.68f}, {1.96f, 3.68f}, {1.96f, 3.52f}});
    }
} // namespace ProbeExample
