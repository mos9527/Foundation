#pragma once
#include <Bindings/ImGui.hpp>
#include <Renderer/Renderer.hpp>
#include "Shaders/ProbePreview.h"

namespace Editor
{
    struct Workspace;
    struct ScriptComponent;
    void ProbeExposureSlider(const char* label, float& ev, const char* help);

    // A node can have both a reflection probe and a diffuse field open in the same frame.
    struct ProbePreview
    {
        void DrawCapture(Workspace& w, ScriptComponent const* reflection = nullptr);
        void DrawField(Workspace& w, size_t region);
        void Reset();

    private:
        void DrawSlices(Workspace& w, FProbeVolume const& field, GPUScene::ProbeAtlasInfo const& info);
        struct Target
        {
            UniquePtr<Renderer> graph;
            ImTextureID image{};
            uint32_t capacity{};
            uint64_t revision{};
            ProbePreviewPush params{};

            void Reset();
            void Render(Workspace& w, bool field, ProbePreviewPush const& next, uint64_t hash);
        } capture, volume;

        int mip{}, mode{}, normal{2}, coefficient{}, channel{}, brick{-1};
        int axes[3]{1, 2, 1}, slices[3]{-1, -1, -1};
        float captureEV{}, fieldEV{}, atlasEV{};
        bool outlines{true};
        uint3 selected{};
        uint32_t atlasBase{};
        uint3 atlasExtent{};
        ProbeVolumeHandle selectedField;
    };
} // namespace Editor
