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

    DemoScene::DemoScene(GPUScene& gpu, argh::parser const& args, bool rotunda) : gpu(gpu), rotunda(rotunda)
    {
        if (rotunda)
            BuildRotunda();
        else
            BuildRooms();
        auto ball = Upload(gpu, Examples_MakeSphereMesh(.48f));
        instances.push_back({.transform = rotunda ? float3(0, 1.05f, 0) : float3(0, .55f, .7f),
                             .resourceIndex = ball.index});
        gpu.Join();
        args("receiver", 0.f) >> receiver;
        receiver = std::clamp(receiver, -3.f, 3.f);
        args("sky", 1.f) >> sky;
        args("sun", rotunda ? -30.f : 0.f) >> angle;
        sun = rotunda || args.params().contains("sun");
    }

    void DemoScene::BuildRooms()
    {
        grid = {{-4.01f, -.01f, -2.01f}, {4.01f, 3.01f, 2.01f}, {16, 7, 10}};
        auto box = Upload(gpu, Examples_MakeBoxMesh(1));
        auto wall = [&](float3 p, float3 scale, uint32_t m = 0)
        { instances.push_back({.transform = p, .scale = scale, .materialIndex = m, .resourceIndex = box.index}); };
        wall({0, -.1f, 0}, {8, .2f, 4});
        wall({0, 3.1f, 0}, {8, .2f, 4});
        wall({0, 1.5f, -2.1f}, {8, 3, .2f});
        wall({-4.1f, 1.5f, 0}, {.2f, 3, 4}, 1);
        wall({4.1f, 1.5f, 0}, {.2f, 3, 4}, 2);
        wall({0, 1.5f, -1.2f}, {.14f, 3, 1.6f});
        wall({0, 2.65f, .8f}, {.14f, .7f, 2.4f});
        wall({-2, 2.94f, 0}, {1.4f, .05f, 1.4f}, 3);
        float3 colors[] = {{.75f, .75f, .75f}, {.8f, .075f, .04f}, {.04f, .3f, .8f}, {1, 1, 1}};
        materials.resize(4);
        for (int i = 0; i < 4; ++i)
            materials[i] = {.baseColorFactor = float4(colors[i], 1),
                            .emissiveFactor = i == 3 ? float3(6, 4, 2) : float3(0),
                            .roughnessFactor = .9f,
                            .ior = 1.5f};
    }

    void DemoScene::Commit(float sunAngle) const
    {
        auto t = gpu.BeginScene(uint32_t(instances.size()), uint32_t(materials.size()), sun ? 3 : 2, false, 0,
                                probes.IsValid() ? 1 : 0);
        std::copy(instances.begin(), instances.end(), t.instances.begin());
        t.instances.back().transform.x = receiver;
        std::copy(materials.begin(), materials.end(), t.materials.begin());
        t.lights[0] = {.flags = kGSLightTypeEnvironment,
                       .color = rotunda ? float3(.016f, .03f, .063f) : float3(.12f, .15f, .2f),
                       .power = sky};
        if (sun)
            t.lights[2] = {
                .flags = kGSLightTypeDirectional | to_integer(GSLightFlagsBits::UseShadow),
                .color = {1, .94f, .8f},
                .power = 2,
                .direction = {sin(radians(sunAngle)), -.6f * cos(radians(sunAngle)), -.8f * cos(radians(sunAngle))}};
        t.lights[1] = {.flags = kGSLightTypePoint | to_integer(GSLightFlagsBits::UseShadow),
                       .color = {1, .85f, .6f},
                       .power = rotunda ? 4.5f : 3.f,
                       .position = rotunda ? float3(0, 2.85f, 0) : float3(-2, 2.4f, 0)};
        if (probes.IsValid())
            t.probeVolumes[0] = probes;
        gpu.EndScene(t);
    }
} // namespace ProbeExample
