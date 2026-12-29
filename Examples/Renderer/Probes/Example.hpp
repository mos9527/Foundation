#pragma once
#include <argh.h>
#include <functional>
#include "../Examples.hpp"

namespace ProbeExample
{
    GeometryHandle Upload(GPUScene& gpu, FImportedMesh mesh);

    struct DemoScene
    {
        GPUScene& gpu;
        Vector<GSInstance> instances{GLOBAL_ALLOC}; // The moving receiver is always last.
        Vector<GSMaterial> materials{GLOBAL_ALLOC};
        FProbeGrid grid;
        ProbeVolumeHandle probes;
        float sky = 1, angle = 0, receiver = 0;
        bool rotunda{}, sun{};
        size_t relocated{};

        DemoScene(GPUScene& gpu, argh::parser const& args, bool rotunda);
        void BuildRooms();
        void BuildRotunda();
        String PrepareProbes(ExampleVulkanContext& ctx, argh::parser const& args, FProbeVolume& volume,
                             double& seconds);
        void Commit(float sunAngle) const;
        void Commit() const { Commit(angle); }
    };

    struct BrickOverlay
    {
        struct Level
        {
            uint32_t bricks{}, first{}, vertices{};
        };
        Array<Level, 3> levels{};
        RHIDeviceScopedHandle<RHIBuffer> buffer;
        bool visible{};
        uint32_t mask{7};
        float cut{1};

        void Upload(RHIDevice* device, FProbeVolume const& field);
        void Controls(ExampleInputState& input);
        void AddPass(Renderer* r, RendererOutputs const& out, ResourceHandle image) const;
    };

    void CheckBrickLayout();
    void CheckStaticMeshLOD(ExampleVulkanContext& ctx);
    void CheckProbes(ExampleVulkanContext& ctx);
    void CheckDirect(ExampleVulkanContext& ctx);
    void ProfileRelighting(DemoScene& demo);
    void ProfileLookup(Renderer* r, std::function<void(uint32_t)> const& prepareFrame);
} // namespace ProbeExample
