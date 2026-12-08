#define SDL_MAIN_HANDLED
#define FOUNDATION_EXAMPLES_IMPLEMENTATION
#include "Example.hpp"

namespace ProbeExample
{
    GeometryHandle Upload(GPUScene& gpu, FImportedMesh mesh)
    {
        mesh.Optimize();
        mesh.ClusterizeDAG();
        mesh.Quantize();
        GeometryHandle result;
        CHECK(gpu.Upload(mesh, result) == GPUScene::Result::Ready);
        return result;
    }

    Rooms::Rooms(GPUScene& gpu, argh::parser const& args) : gpu(gpu)
    {
        box = Upload(gpu, Examples_MakeBoxMesh(1));
        ball = Upload(gpu, Examples_MakeSphereMesh(.48f));
        gpu.Join();
        args("receiver", 0.f) >> receiver;
        receiver = std::clamp(receiver, -3.f, 3.f);
        args("sky", 1.f) >> sky;
        args("sun", 0.f) >> angle;
        sun = args.params().find("sun") != args.params().end();
    }

    void Rooms::Fill(GPUScene::GPUSceneTables& t, float sunAngle) const
    {
        auto wall = [&](int i, float3 p, float3 scale, uint32_t m = 0)
        { t.instances[i] = {.transform = p, .scale = scale, .materialIndex = m, .resourceIndex = box.index}; };
        wall(0, {0, -.1f, 0}, {8, .2f, 4});
        wall(1, {0, 3.1f, 0}, {8, .2f, 4});
        wall(2, {0, 1.5f, -2.1f}, {8, 3, .2f});
        wall(3, {-4.1f, 1.5f, 0}, {.2f, 3, 4}, 1);
        wall(4, {4.1f, 1.5f, 0}, {.2f, 3, 4}, 2);
        wall(5, {0, 1.5f, -1.2f}, {.14f, 3, 1.6f});
        wall(6, {0, 2.65f, .8f}, {.14f, .7f, 2.4f});
        wall(7, {-2, 2.94f, 0}, {1.4f, .05f, 1.4f}, 3);
        t.instances[8] = {.transform = {receiver, .55f, .7f}, .resourceIndex = ball.index};
        float3 colors[] = {{.75f, .75f, .75f}, {.8f, .075f, .04f}, {.04f, .3f, .8f}, {1, 1, 1}};
        for (int i = 0; i < 4; ++i)
            t.materials[i] = {.baseColorFactor = float4(colors[i], 1),
                              .emissiveFactor = i == 3 ? float3(6, 4, 2) : float3(0),
                              .roughnessFactor = .9f,
                              .ior = 1.5f};
        t.lights[0] = {.flags = kGSLightTypeEnvironment, .color = {.12f, .15f, .2f}, .power = sky};
        if (sun)
            t.lights[2] = {
                .flags = kGSLightTypeDirectional | to_integer(GSLightFlagsBits::UseShadow),
                .color = {1, .94f, .8f},
                .power = 2,
                .direction = {sin(radians(sunAngle)), -.6f * cos(radians(sunAngle)), -.8f * cos(radians(sunAngle))}};
        t.lights[1] = {.flags = kGSLightTypePoint | to_integer(GSLightFlagsBits::UseShadow),
                       .color = {1, .85f, .6f},
                       .power = 3,
                       .position = {-2, 2.4f, 0}};
    }
} // namespace ProbeExample
