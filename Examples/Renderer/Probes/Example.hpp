#pragma once
#include <argh.h>
#include "../Examples.hpp"

namespace ProbeExample
{
    GeometryHandle Upload(GPUScene& gpu, FImportedMesh mesh);

    struct Rooms
    {
        GPUScene& gpu;
        GeometryHandle box, ball;
        ProbeVolumeHandle probes;
        float sky = 1, angle = 0, receiver = 0;
        bool sun{};
        size_t relocated{};

        Rooms(GPUScene& gpu, argh::parser const& args);
        String PrepareProbes(ExampleVulkanContext& ctx, argh::parser const& args, FProbeVolume& volume,
                             double& seconds);
        void Fill(GPUScene::GPUSceneTables& scene, float sunAngle) const;
        void Commit(float sunAngle) const;
        void Commit() const { Commit(angle); }
    };

    void CheckStaticMeshLOD(ExampleVulkanContext& ctx);
    void CheckProbes(ExampleVulkanContext& ctx);
    void CheckDirect(ExampleVulkanContext& ctx);
    void ProfileRelighting(Rooms& rooms);
    void ProfileLookup(Renderer* r);
} // namespace ProbeExample
