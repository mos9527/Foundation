#define SDL_MAIN_HANDLED
#define FOUNDATION_EXAMPLES_IMPLEMENTATION
#include "VolumeCornell.hpp"
#include <Renderer/Rasterizer/ProbeBake.hpp>

namespace VolumeExample
{
    void Cornell::Commit(GPUScene& gpu, Span<const GSVolume> fog, ProbeVolumeHandle probes, bool glass) const
    {
        const bool mixed = lights && preset == Preset::Mixed;
        const bool bounce = lights && preset == Preset::Bounce;
        const bool emitter = lights && preset == Preset::Emitter;
        const uint32_t count = 7u + uint32_t(blocker);
        const uint32_t analyticLights = mixed ? 1 + lamps : bounce ? 2 : 0;
        auto scene = gpu.BeginScene(count + (glass ? 2 : 0), glass ? 6 : 4, 1 + analyticLights, false,
                                    uint32_t(fog.size()), probes.IsValid() ? 1 : 0);
        if (probes.IsValid())
            scene.probeVolumes[0] = probes;
        std::copy(fog.begin(), fog.end(), scene.volumes.begin());

        auto block = [&](uint32_t id, float3 center, float3 size, uint32_t material = 0, float yaw = 0.f)
        {
            scene.instances[id] = {.transform = center,
                                   .rotation = angleAxis(radians(yaw), float3(0, 1, 0)),
                                   .scale = size,
                                   .materialIndex = material,
                                   .resourceIndex = box.index};
        };
        // A 5.6 m open-front room. No sky light, including through the camera opening.
        block(0, {0, -.06f, 0}, {5.84f, .12f, 5.6f});
        block(1, {0, 5.66f, 0}, {5.84f, .12f, 5.6f});
        block(2, {0, 2.8f, -2.86f}, {5.84f, 5.84f, .12f});
        block(3, {-2.86f, 2.8f, 0}, {.12f, 5.6f, 5.6f}, 1);
        block(4, {2.86f, 2.8f, 0}, {.12f, 5.6f, 5.6f}, 2);
        block(5, {0, 5.56f, -.12f}, {1.95f, .075f, 1.6f}, 3);
        block(6, {1.15f, .73f, 1.02f}, {1.56f, 1.46f, 1.56f}, 0, -17);
        if (blocker)
            block(7, {-1.06f, 1.47f, -.94f}, {1.62f, 2.94f, 1.62f}, 0, 19);

        const float3 colors[] = {{.72f, .70f, .66f}, {.72f, .045f, .028f}, {.04f, .52f, .105f}, {.88f, .87f, .81f}};
        for (uint32_t i = 0; i < 4; ++i)
            scene.materials[i] = {.baseColorFactor = float4(colors[i], 1), .roughnessFactor = .88f, .ior = 1.5f};
        scene.materials[3].emissiveFactor = float3(1, .93f, .80f) * (emitter ? 15.f : mixed ? 3.f : 0.f);
        if (glass)
        {
            for (uint32_t i = 0; i < 2; ++i)
            {
                float side = i ? 1.f : -1.f;
                scene.instances[count + i] = {.transform = {.6f * side, 2.12f, 1.48f},
                                              .rotation = angleAxis(radians(-31.f * side), float3(0, 1, 0)) *
                                                  angleAxis(radians(54.f), float3(1, 0, 0)),
                                              .scale = {2.92f, 1, 3.55f},
                                              .materialIndex = 4 + i,
                                              .resourceIndex = pane.index};
                scene.materials[4 + i] = {.baseColorFactor =
                                              i ? float4(.12f, .63f, .98f, .36f) : float4(.98f, .44f, .09f, .36f),
                                          .roughnessFactor = .38f,
                                          .ior = 1.5f,
                                          .alphaMode = alphaMode};
            }
        }

        scene.lights[0] = {.flags = kGSLightTypeEnvironment, .color = float3(0), .power = 0};
        constexpr uint32_t shadow = to_integer(GSLightFlagsBits::UseShadow);
        if (mixed)
        {
            scene.lights[1] = {.flags = kGSLightTypeSpot | shadow,
                               .color = {1, .95f, .85f},
                               .power = 29,
                               .position = {0, 5.35f, -.12f},
                               .direction = {0, -1, 0},
                               .params = {0, .84f, .15f, 0}};
            for (uint32_t i = 0; i < lamps; ++i)
            {
                float angle = two_pi<float>() * i / lamps;
                scene.lights[i + 2] = {.flags = kGSLightTypePoint | shadow,
                                       .color = i % 2 ? float3(.12f, .35f, 1) : float3(1, .26f, .08f),
                                       .power = 20.f / lamps,
                                       .position = {2.12f * cos(angle), 3.68f, 2.12f * sin(angle)}};
            }
        }
        if (bounce)
        {
            // Aim outwards. The central plumes lie outside both cones, so
            // their color can only come from a surface hit or the probe field.
            for (uint32_t i = 0; i < 2; ++i)
            {
                float side = i ? 1.f : -1.f;
                scene.lights[i + 1] = {.flags = kGSLightTypeSpot | shadow,
                                       .color = float3(1),
                                       .power = 165.f,
                                       .position = {2.14f * side, 1.05f, 1.02f},
                                       .direction = normalize(float3(.52f * side, 1, 0)),
                                       .params = {0, .97f, .885f, 0}};
            }
        }
        gpu.EndScene(scene);
    }

    void Cornell::Submit(GPUScene& gpu, Span<const GSVolume> fog) const { Commit(gpu, fog, active.handle, panes); }

    void Cornell::TransparencyControls(ExampleInputState& input, RendererConfig& cfg)
    {
        auto& method = cfg.transparency;
        const char* label = !panes ? "Off" : alphaMode == GSAlphaMode::Stochastic ? "Stochastic" :
                            kRasterTransparencyNames[uint32_t(method) - 1];
        if (Examples_Button(input, Format("Panes   {}", label)))
        {
            if (!panes)
            {
                panes = true;
                alphaMode = GSAlphaMode::Blended;
                method = RasterTransparency::ForwardReference;
            }
            else if (alphaMode == GSAlphaMode::Stochastic)
                panes = false;
            else if (method == RasterTransparency::ForwardReference)
                method = RasterTransparency::AVBOIT;
            else
                alphaMode = GSAlphaMode::Stochastic;
            if (alphaMode == GSAlphaMode::Blended)
                cfg.froxel.enabled = true;
            cfg.oitView = cfg.froxel.display = 0;
            input.wantResizeOrRebuild = true;
        }
        if (panes && alphaMode == GSAlphaMode::Blended && method == RasterTransparency::AVBOIT)
        {
            Examples_SameLine(input);
            if (Examples_Button(input, cfg.oitAdaptive ? "Adaptive Z" : "Fixed Z"))
            {
                cfg.oitAdaptive = !cfg.oitAdaptive;
                input.wantResizeOrRebuild = true;
            }
            const char* views[]{"Composite", "Depth remap", "Visibility", "Saturation", "Weight floor"};
            if (Examples_Button(input, Format("OIT     {}", views[cfg.oitView])))
            {
                cfg.oitView = (cfg.oitView + 1) % std::size(views);
                cfg.froxel.display = 0;
                input.wantResizeOrRebuild = true;
            }
        }
    }

    String Cornell::Prepare(ExampleVulkanContext& ctx, GPUScene& gpu, bool raster)
    {
        active = {};
        if (!raster || !bake || !lights || preset == Preset::Glow)
            return {};
        auto& entry = cached[2 * uint32_t(preset) + uint32_t(blocker)];
        if (!entry.handle.IsValid())
        {
            // Bump this scene revision when changing the room geometry, materials or light layout.
            uint64_t stamp =
                FNV1a64(0x434f524eu, 3u, uint32_t(preset), uint32_t(blocker), preset == Preset::Mixed ? lamps : 0u);
            FProbeVolume field;
            if (!load.empty())
            {
                if (!LoadProbeVolume(load.c_str(), field) || field.sourceHash != stamp)
                    return Format("APV file {} is invalid or belongs to a different Cornell lighting setup.", load);
                Println("Loaded Cornell APV {}: {} probes, {} samples, {} bounces", load, field.probes.size(),
                        field.paths, field.bounces);
                load.clear();
            }
            else
            {
                if (!ctx.device->GetCapabilities().raytracingInline)
                {
                    Println("No inline RT for APV baking. Use --apv-load with a matching Cornell field. Running "
                            "without probes.");
                    return {};
                }
                Commit(gpu, {}, {}, false);
                ProbeBakeSettings settings{
                    .grid = {{-2.81f, -.01f, -2.81f}, {2.81f, 5.61f, 2.81f}, uint3(quality.axisProbes)}};
                settings.visibility = settings.adaptive = true;
                settings.precomputeRadianceTransfer = false;
                settings.surfaceCache = false;
                settings.samples = quality.samples;
                settings.bounces = quality.bounces;
                settings.subdivisionLevels = quality.levels;
                settings.maxProbes = quality.maxProbes;
                String error;
                auto start = SDL_GetTicksNS();
                if (!BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, settings, field, error))
                    return error.empty() ? String("Cornell APV bake failed.") : error;
                field.sourceHash = stamp;
                Println("Baked Cornell APV: {} probes, {} bricks, {} samples, {} bounces in {:.3f}s",
                        field.probes.size(), field.bricks.size(), field.paths, field.bounces,
                        double(SDL_GetTicksNS() - start) * 1e-9);
            }
            if (!save.empty())
            {
                if (!SaveProbeVolume(save.c_str(), field))
                    return Format("Could not save Cornell probes to {}", save);
                save.clear();
            }
            if (gpu.Upload(field, entry.handle) != GPUScene::Result::Ready)
                return "Could not upload Cornell probes.";
            entry.probes = uint32_t(field.probes.size());
            entry.paths = field.paths;
        }
        active = entry;
        return {};
    }
} // namespace VolumeExample
