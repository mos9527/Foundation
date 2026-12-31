// --test --capture=cases.png renders one APV with both baked and live corner visibility.
#include "Examples.hpp"
#include <Renderer/Rasterizer.hpp>
#include <Renderer/Rasterizer/ProbeBake.hpp>
#include <argh.h>
#include <glm/gtc/packing.hpp>
#include <stb_image_write.h>

namespace
{
    constexpr float kPitch = 3.6f;
    constexpr float3 kX{1, 0, 0}, kY{0, 1, 0};

    enum Station : uint32_t { Window, Beam, Corner, Blinds, Oblique, Relief, Solid, Count };
    struct Shot
    {
        const char* name;
        const char* subject;
        float3 eye, target;
        float fov;
    };
    constexpr Shot kShots[] = {
        {"window", "Window jamb and curtain folds", {-1.12f, 1.65f, 1.68f}, {-.04f, 1.57f, .08f}, 42},
        {"beam", "Beam under a 3 cm ceiling", {.68f, 1.62f, 2.43f}, {-.1f, 2.21f, .96f}, 31},
        {"corner", "Wall return, cornice and ceiling", {.04f, 1.58f, 1.35f}, {1.23f, 2.04f, .18f}, 34},
        {"blinds", "Slats and narrow gaps", {.86f, 1.02f, 1.72f}, {0, 1.34f, .09f}, 40},
        {"oblique", "Slant wall crossing the floor grid", {-.76f, .63f, 1.84f}, {0, .14f, .17f}, 31},
        {"relief", "Mapped normals under an overhang", {-.4f, 1.24f, 1.68f}, {0, 1.52f, .15f}, 40},
        {"solid", "Control: blinds against a thick wall", {.86f, 1.02f, 1.72f}, {0, 1.34f, .09f}, 40},
    };
    static_assert(std::size(kShots) == Count);

    FExampleOrbitCamera Home(uint32_t index)
    {
        auto const& shot = kShots[index];
        return {.center = shot.target + kX * (kPitch * index),
                .radius = distance(shot.eye, shot.target),
                .rot = quatLookAtRH(normalize(shot.target - shot.eye), kY),
                .fovY = radians(shot.fov)};
    }

    TextureHandle MakeRelief(GPUScene& gpu)
    {
        constexpr uint32_t size = 128;
        FTexture map(GLOBAL_ALLOC);
        map.Initialize(RHIResourceFormat::R8G8B8A8Unorm, RHITextureDimension::E2D, size, size);
        map.bytes.resize(map.GetSize());
        for (uint32_t y = 0; y < size; ++y)
            for (uint32_t x = 0; x < size; ++x)
            {
                float2 p = float2(x, y) * (two_pi<float>() / size);
                float3 n = normalize(float3(.56f * sin(12 * p.x + 3 * sin(5 * p.y)),
                                            .4f * cos(19 * p.y + 2 * sin(7 * p.x)), 1));
                uint32_t rgba = packUnorm4x8(float4(n * .5f + .5f, 1));
                std::memcpy(map.bytes.data() + 4 * (y * size + x), &rgba, sizeof(rgba));
            }
        TextureHandle handle;
        CHECK(gpu.Upload(map, handle) == GPUScene::Result::Ready);
        return handle;
    }

    struct Gallery
    {
        enum Material : uint32_t { Plaster, Trim, Linen, Stone, Outside, Inside, Materials };
        Vector<GSInstance> blocks{GLOBAL_ALLOC};
        TextureHandle normal;

        explicit Gallery(GPUScene& gpu)
        {
            auto mesh = Examples_MakeBoxMesh(1);
            mesh.Optimize();
            mesh.ClusterizeDAG();
            mesh.Quantize();
            GeometryHandle cube;
            CHECK(gpu.Upload(mesh, cube) == GPUScene::Result::Ready);
            normal = MakeRelief(gpu);
            gpu.Join();
            CHECK(gpu.BeginTextureFrame());
            for (uint32_t i = 0; i < Count; ++i)
                Booth(i, cube);
        }

        void Booth(uint32_t i, GeometryHandle cube)
        {
            auto box = [&](float3 center, float3 size, Material material = Plaster, quat rot = quat(0, 0, 0, 1))
            {
                blocks.push_back({.transform = center + kX * (kPitch * i), .rotation = rot, .scale = size,
                                  .materialIndex = material, .resourceIndex = cube.index});
            };

            // Overlap the shell at the seams. No interior point has a light path to a red emitter.
            for (float side : {-1.f, 1.f})
                box({1.63f * side, 1.55f, 1}, {.2f, 4, 4.9f});
            box({0, -.1f, 1}, {3.3f, .2f, 4.8f});
            box({0, 1.3f, 3.18f}, {3.28f, 3, .12f}, Inside);
            bool roof = i == Beam || i == Corner;
            float top = i == Beam ? 2.39f : i == Corner ? 2.18f : 2.55f;
            box({0, top + .015f, 1}, {3.28f, .03f, 4.8f});
            if (roof)
                box({0, 3.44f, 1.1f}, {3.22f, .08f, 4.2f}, Outside);
            else
                box({0, 1.25f, -1.16f}, {3.24f, 2.9f, .08f}, Outside);

            float thickness = i == Solid ? 1.f : .025f;
            float rear = i == Relief ? .16f : i == Oblique ? .18f : 0;
            box({0, 1.27f, rear - .5f * thickness}, {3.4f, 2.9f, thickness}, i == Relief ? Stone : Plaster,
                angleAxis(radians(i == Oblique ? 17.f : 0.f), kY));

            switch (i)
            {
            case Window:
                box({-.36f, 1.3f, .105f}, {.32f, 2.65f, .24f}, Trim);
                box({.89f, 1.3f, .035f}, {.055f, 2.6f, .09f}, Trim);
                box({.67f, 1.82f, .032f}, {1.76f, .05f, .084f}, Trim);
                box({.65f, 2.34f, .16f}, {1.85f, .1f, .33f}, Trim);
                for (int j = 0; j < 14; ++j)
                    box({-.14f + .06f * j, 1.21f, .13f}, {.126f, 2.18f, .009f}, Linen,
                        angleAxis(radians(j % 2 ? 61.f : -61.f), kY));
                break;
            case Beam:
                box({0, top - .16f, .81f}, {3.22f, .34f, .32f});
                box({0, top - .34f, .81f}, {3.22f, .035f, .36f}, Trim);
                for (float side : {-1.f, 1.f})
                    box({.72f * side, top - .045f, 1.47f}, {.22f, .1f, .67f}, Linen);
                break;
            case Corner:
                box({1.33f, 1.12f, .135f}, {.43f, 2.27f, .32f}, Trim);
                box({1.49f, top - .078f, 1.45f}, {.12f, .08f, 3.f}, Linen);
                box({0, top - .06f, .04f}, {3.16f, .075f, .1f}, Linen);
                break;
            case Blinds:
            case Solid:
                for (int j = 0; j < 10; ++j)
                    box({0, .59f + .16f * j, .118f}, {1.84f, .018f, .225f}, Linen,
                        angleAxis(radians(27.f), kX));
                for (float side : {-1.f, 1.f})
                    box({.94f * side, 1.3f, .11f}, {.06f, 1.72f, .245f}, Trim);
                break;
            case Oblique:
                for (int j = -2; j <= 2; ++j)
                    box({.5f * j, .4f, .205f - .5f * j * tan(radians(17.f))}, {.06f, .84f, .1f}, Trim,
                        angleAxis(radians(17.f), kY));
                break;
            case Relief:
                box({0, 1.76f, .33f}, {2.36f, .17f, .4f}, Stone);
                box({0, 1.84f, .35f}, {2.44f, .04f, .45f}, Trim);
                break;
            }
        }

        void Commit(GPUScene& gpu, ProbeVolumeHandle probes = {}) const
        {
            auto scene = gpu.BeginScene(uint32_t(blocks.size()), Materials, 1);
            std::copy(blocks.begin(), blocks.end(), scene.instances.begin());
            constexpr float albedo[] = {.68f, .18f, .86f, .57f, 0, 0};
            for (uint32_t i = 0; i < Materials; ++i)
                scene.materials[i] = {.baseColorFactor = float4(float3(albedo[i]), 1),
                                      .roughnessFactor = 1, .ior = 1.5f};
            scene.materials[Stone].normalTexture = normal.index;
            scene.materials[Outside].emissiveFactor = {12, 1.5f, 0};
            scene.materials[Inside].emissiveFactor = {0, .72f, 1.2f};
            scene.lights[0] = {.flags = kGSLightTypeEnvironment, .power = 0};
            if (probes.IsValid())
                scene.probeField = probes;
            gpu.EndScene(scene);
        }
    };

    String Bake(ExampleVulkanContext& ctx, GPUScene& gpu, Gallery const& gallery, argh::parser const& args,
                String& stats)
    {
        float shift{};
        args("shift", 0.f) >> shift;
        float3 lower = float3(-1.91f, -.91f, -.93f) + shift;
        ProbeBakeSettings settings{.grid = {lower, lower + float3(kPitch * float(Count), 5.4f, 5.4f), {2 * Count + 1, 4, 4}},
                                   .bounces = 2, .visibility = true, .adaptive = true,
                                   .precomputeRadianceTransfer = false, .surfaceCache = false};
        args("samples", 512) >> settings.samples;
        args("seed", 0) >> settings.seed;
        if (args["budget"] || args.params().contains("budget"))
            return "The APV --budget option was removed. Use --levels to control local subdivision.";
        args("levels", 2) >> settings.subdivisionLevels;
        FProbeVolume field;
        FProbeDebug debug;
        String error;
        if (!BakeProbeVolume(ctx.device, *ctx.pipelineCache, ctx.jobs.get(), gpu, settings, field, error, &debug))
            return error;
        if (field.cellVisibility.empty())
            return "Bake produced no octant visibility.";
        if (args["test"] && args["shared-faces"])
        {
            CHECK(debug.blockedQuadrants <= debug.disputedQuadrants);
            CHECK(field.sharedFaces.empty() == (debug.faceCornerRays == 0 && debug.surfacePlanes == 0));
            Vector<unsigned char> bytes(GLOBAL_ALLOC);
            FProbeVolume decoded;
            CHECK(EncodeProbeVolume(field, bytes) && DecodeProbeVolume(bytes, decoded));
            CHECK(decoded.sharedFaces == field.sharedFaces);
            field = std::move(decoded);
        }
        ProbeVolumeHandle handle;
        if (gpu.Upload(field, handle) != GPUScene::Result::Ready)
            return "Could not upload the probe field.";
        gallery.Commit(gpu, handle);
        stats = Format("{} probes | {} bricks | {}/{} leaves disagree | {} uncovered", field.probes.size(),
                       field.bricks.size(), debug.disagreeingCells, debug.leafCells, debug.uncoveredCells);
        Println("APV: {} | {} paths, seed {}, grid shift {} m", stats, settings.samples, settings.seed, shift);
        return {};
    }

    enum View : uint32_t { Compare, Octants, Exact, Reference, Bricks, Validity, Weights, Irradiance };
    constexpr const char* kViews[] = {
        "Compare", "Octants", "Exact RT", "PT", "Bricks", "Validity", "Weights", "Irradiance"};

    void CompareLighting(Renderer* r, RendererOutputs& out, RendererOutputs const& exact, ResourceHandle baseline)
    {
        auto size = out.extent;
        auto src = out.diffuse;
        CHECK(out.aovFormat == RHIResourceFormat::R16G16B16A16SignedFloat && out.aovFormat == exact.aovFormat);
        const bool faces = baseline != kInvalidHandle;
        out.extent.x *= faces ? 5 : 3;
        out.diffuse = r->CreateResource("APV comparison",
            RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage |
                                    RHITextureUsageBits::TransferSource,
                           .extent = {out.extent.x, out.extent.y, 1}, .format = out.aovFormat});
        r->CreatePass("Compare APV visibility", RHIDeviceQueueType::Graphics, 0,
            [=](PassHandle pass, Renderer* r)
            {
                auto file = faces ? "Data/Shaders/ProbeStressCompareFaces.spv" : "Data/Shaders/ProbeStressCompare.spv";
                r->BindShader(pass, RHIShaderStageBits::Compute, "main", r->GetApplication()->ResolveRelativePathBase(file));
                RHITextureViewDesc view{.format = out.aovFormat, .range = RHITextureSubresourceRange::Create()};
                constexpr auto cs = RHIPipelineStageBits::ComputeShader;
                r->BindTextureSRV(pass, src, "octants", cs, view);
                if (faces) r->BindTextureSRV(pass, baseline, "original", cs, view);
                r->BindTextureSRV(pass, exact.diffuse, "exactRT", cs, view);
                r->BindTextureUAV(pass, out.diffuse, "panels", cs, view);
            },
            [=](PassHandle pass, Renderer* r, RHICommandList* cmd)
            {
                r->CmdSetPipeline(pass, cmd);
                r->CmdDispatch(pass, cmd, {size.x, size.y, 1});
            });
    }

    struct Preview
    {
        uint32_t index{};
        View view{Compare};
        FExampleOrbitCamera camera;
        RendererConfig cfg{.viewFlags = ViewFlagsBits::AOVDiffuse, .materialFlags = MaterialFlagsBits::DbgDiffuseOnly,
                           .cullFlags = CullFlagsBits::Frustum | CullFlagsBits::Backface,
                           .temporalReconstruction = true}; // FP16 diffuse without TAA.
        RendererUBO ubo{};
        ExampleInputState input;
        bool hud{true};
        bool useFaces{};
        uint32_t Columns() const { return view == Compare ? (useFaces ? 5 : 3) : 1; }
        ResourceHandle linear{kInvalidHandle}, png{kInvalidHandle};
        RHIExtent2D output{};

        void Setup(Renderer* r, GPUScene& gpu, RHIExtent2D extent, bool test, bool capture)
        {
            cfg.renderExtent = extent;
            cfg.probeDebug = view >= Bricks ? view - Bricks + 1 : 0;
            cfg.probeExactVisibility = view == Exact;
            cfg.probeSharedVisibility = useFaces;
            r->BeginSetup();
            auto resources = CreateGPUSceneRendererResources(r, &gpu);
            BuildGPUSceneUpdatePass(r, resources);
            RendererOutputs out;
            if (view == Reference)
                Example_BuildExampleProgressivePathTracerRenderGraph(r, &ubo, resources, cfg, out);
            else
            {
                ResourceHandle baseline = kInvalidHandle;
                if (view == Compare && useFaces)
                {
                    auto stock = cfg;
                    stock.probeSharedVisibility = false;
                    RendererOutputs original;
                    BuildRasterRenderGraph(r, &ubo, resources, stock, original, {});
                    baseline = original.diffuse;
                }
                BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
                if (view == Compare)
                {
                    auto rt = cfg;
                    rt.probeExactVisibility = true;
                    RendererOutputs exact;
                    BuildRasterRenderGraph(r, &ubo, resources, rt, exact, {});
                    CompareLighting(r, out, exact, baseline);
                }
            }
            output = out.extent;
            if (test)
                linear = Examples_ReadbackColor(r, out.diffuse, output, 8);
            if (!test || capture)
            {
                auto image = Examples_BuildTonemappingPass(r, &ubo, out, !capture);
                if (capture)
                    png = Examples_ReadbackRGBA8(r, image, output);
                else
                    RenderUtils::createCSDebugTextPassBackBuffer(r, "Probe stress controls", Examples_HudLines(input));
            }
            r->EndSetup();
            ubo.accumulatedFrames = 0;
            ubo.ptMaxBounces = 4;
        }

        void Controls(RHIExtent2D size, StringView stats, float dt)
        {
            auto before = view;
            bool wasFaces = useFaces;
            if (input.KeyPressed(SDLK_F)) useFaces = !useFaces;
            bool reset = input.KeyPressed(SDLK_R);
            if (input.KeyPressed(SDLK_H)) hud = !hud;
            if (input.KeyPressed(SDLK_SPACE)) view = view == Octants ? Exact : Octants;
            if (input.KeyPressed(SDLK_C)) view = Compare;
            if (input.KeyPressed(SDLK_P)) view = Reference;
            Examples_PushScale(input, 1);
            auto button = [&](StringView label, bool selected)
            {
                Examples_SameLine(input, 4);
                if (selected) Examples_PushColor(input, 104, 244, 203);
                bool click = Examples_Button(input, label);
                if (selected) Examples_PopColor(input);
                return click;
            };
            if (hud) Examples_Text(input, "Case");
            for (uint32_t i = 0; i < Count; ++i)
                if ((hud && button(Format("{} {}", i + 1, kShots[i].name), index == i)) || input.KeyPressed(SDLK_1 + i))
                {
                    index = i;
                    reset = true;
                }
            if (hud)
            {
                Examples_Text(input, "View");
                for (uint32_t i = 0; i < std::size(kViews); ++i)
                    if (button(kViews[i], i == view))
                        view = View(i);
                if (button("Shared faces [F]", useFaces)) useFaces = !useFaces;
                Examples_Text(input, Format("{} | {}", kShots[index].subject, stats));
                if (view == Compare)
                {
                    constexpr const char* normal[] = {"Octants", "Exact RT", "Orange: extra red | Cyan: missing blue"};
                    constexpr const char* shared[] = {"Octants", "Shared faces", "Exact RT", "Octants error",
                                                      "Faces error"};
                    for (uint32_t col = 0; col < Columns(); ++col)
                    {
                        input.uiX = int(col * size.x / Columns()) + 16;
                        if (col)
                            input.uiY = input.uiLastItemY;
                        Examples_Text(input, useFaces ? shared[col] : normal[col]);
                    }
                }
                input.uiY = std::max(input.uiY, int(size.y) - 52);
                Examples_Text(input, "Space: Octants / Exact RT | C: compare | P: PT | R: reset | H: hide");
                Examples_Text(input, FExampleOrbitCamera::kControlsText);
            }
            Examples_PopScale(input);
            input.wantResizeOrRebuild |= before != view || wasFaces != useFaces;
            if (reset)
                camera = Home(index);
            if (camera.Update(input, dt) || reset)
                ubo.accumulatedFrames = 0;
        }

        bool Measure(Renderer* r) const
        {
            auto* pixels = r->DerefResource(linear).Get<RHIBuffer*>()->Map<uint16_t>();
            uint32_t w = cfg.renderExtent.x, h = cfg.renderExtent.y;
            uint32_t variants = useFaces ? 2 : 1;
            for (uint32_t i = 0; i < variants; ++i)
            {
                uint32_t leaks = 0, drops = 0;
                float peak = 0, signal = 0;
                double excess = 0, loss = 0;
                for (uint32_t y = 0; y < h; ++y)
                    for (uint32_t x = 0; x < w; ++x)
                    {
                        auto* row = pixels + 4 * (output.x * y + x);
                        auto* a = row + 4 * w * i;
                        auto* b = row + 4 * w * variants;
                        float red = unpackHalf1x16(a[0]) - unpackHalf1x16(b[0]);
                        float blue = unpackHalf1x16(b[2]) - unpackHalf1x16(a[2]);
                        if (!std::isfinite(red) || !std::isfinite(blue))
                            return false;
                        leaks += red > .02f;
                        drops += blue > .02f;
                        peak = std::max(red, peak);
                        excess += std::max(0.f, red);
                        loss += std::max(0.f, blue);
                        signal = std::max(signal, unpackHalf1x16(b[2]));
                    }
                double count = double(w) * h;
                if (useFaces)
                    Println("{} {:8}  red+ >.02: {:6.2f}%  mean+ {:.6f}  peak+ {:.4f}  blue- >.02: {:6.2f}%  mean- {:.6f}",
                            i ? "faces" : "stock", kShots[index].name, 100 * leaks / count, excess / count, peak,
                            100 * drops / count, loss / count);
                else
                    Println("{:8}  red+ >.02: {:6.2f}%  mean+ {:.5f}  peak+ {:.4f}  blue- >.02: {:6.2f}%",
                            kShots[index].name, 100 * leaks / count, excess / count, peak, 100 * drops / count);
                if (signal <= 0)
                    return false;
            }
            return true;
        }
    };

    String Run(ExampleVulkanContext& ctx, SDL_Window* window, GPUScene& gpu, argh::parser const& args)
    {
        Preview p;
        p.useFaces = args["shared-faces"];
        auto shot = args.params().find("case");
        if (shot != args.params().end())
        {
            while (p.index < Count && shot->second != kShots[p.index].name) ++p.index;
            if (p.index == Count) return Format("Unknown case: {}", shot->second.c_str());
        }
        bool test = args["test"];
        auto path = args.params().find("capture");
        bool capture = path != args.params().end();
        uint32_t debug{}, spp{}, frames{};
        args("debug", 0) >> debug;
        args("spp", 128) >> spp;
        args("frames", 0) >> frames;
        if (debug > 4 || spp == 0) return "Use --debug=1..4 and positive --spp.";
        if (args["reference"]) p.view = Reference;
        else if (args["exact"]) p.view = Exact;
        else if (args["octants"]) p.view = Octants;
        else if (debug) p.view = View(Bricks + debug - 1);
        if (test && p.view != Compare) return "--test requires the comparison view.";
        if (!ctx.device->GetCapabilities().raytracingInline)
            return "The APV stress test requires inline ray tracing.";
        Gallery gallery(gpu);
        gallery.Commit(gpu);
        String stats;
        if (window || p.view != Reference)
        {
            if (auto error = Bake(ctx, gpu, gallery, args, stats); !error.empty())
                return error;
        }
        if (window)
        {
            p.camera = Home(p.index);
            uint64_t last = SDL_GetTicksNS();
            while (true)
            {
                Examples_BeginFrameInput(p.input);
                if (Examples_PollEvents(window, ctx, p.input)) break;
                auto now = SDL_GetTicksNS();
                auto size = ctx.renderer->GetSwapchainExtent();
                p.Controls(size, stats, std::min(.05f, float(now - last) * 1e-9f));
                last = now;
                if (p.input.wantResizeOrRebuild)
                {
                    Examples_ResetRenderer(ctx);
                    size.x /= p.Columns();
                    p.Setup(ctx.renderer.get(), gpu, max(Examples_RenderExtent(size), RHIExtent2D(16)), false, false);
                    p.input.wantResizeOrRebuild = false;
                }
                gpu.UpdateUBO(p.ubo);
                Examples_UpdateCameraUBO(p.ubo, ctx.renderer.get(), p.camera, p.cfg);
                Examples_NewFrame(window, ctx);
                if (p.view == Reference) ++p.ubo.accumulatedFrames;
                if (frames && --frames == 0) break;
            }
            return {};
        }

        RHIExtent2D size{};
        args("width", test ? 384 : 640) >> size.x;
        args("height", test ? 240 : 480) >> size.y;
        if (size.x < 16 || size.y < 16 || size.x > 4096 || size.y > 4096) return "Invalid capture size.";
        if (size.x * p.Columns() > 16384) return "Comparison width exceeds 16384 pixels.";
        auto* r = ctx.renderer.get();
        p.Setup(r, gpu, size, test, capture);
        uint32_t rows = test && shot == args.params().end() ? Count : 1;
        Vector<uint8_t> sheet(GLOBAL_ALLOC);
        for (uint32_t row = 0; row < rows; ++row, ++p.index)
        {
            p.camera = Home(p.index);
            gpu.UpdateUBO(p.ubo);
            Examples_UpdateCameraUBO(p.ubo, r, p.camera, p.cfg);
            uint32_t samples = p.view == Reference ? spp : 1;
            p.ubo.accumulatedFrames = 0;
            while (p.ubo.accumulatedFrames < samples)
            {
                p.ubo.ptSamplesPerPixel = std::min(4u, samples - p.ubo.accumulatedFrames);
                Examples_NewFrame(r);
                p.ubo.accumulatedFrames += p.ubo.ptSamplesPerPixel;
            }
            r->WaitForFrame();
            if (test && !p.Measure(r)) return Format("Invalid comparison for {}", kShots[p.index].name);
            if (capture)
            {
                auto* pixels = r->DerefResource(p.png).Get<RHIBuffer*>()->Map<uint8_t>();
                sheet.insert(sheet.end(), pixels, pixels + 4 * p.output.x * p.output.y);
            }
        }
        if (capture)
        {
            for (size_t i = 3; i < sheet.size(); i += 4) sheet[i] = 255;
            if (!stbi_write_png(path->second.c_str(), p.output.x, p.output.y * rows, 4, sheet.data(), 0))
                return Format("Could not write {}", path->second.c_str());
        }
        return {};
    }
} // namespace

int main(int argc, char** argv)
{
    argh::parser args(argc, argv, argh::parser::PREFER_PARAM_FOR_UNREG_OPTION);
    bool headless = args["test"] || args.params().contains("capture");
    SDL_Window* window = headless ? nullptr : SDL_CreateWindow(
        FOUNDATION_APPLICATION_TITLE("APV leak stress test"), 1536, 600, Examples_SDLWindowFlagsVulkan);
    CHECK(headless || window);
    auto ctx = Examples_InitVulkan(window, argc, argv);
    GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, {});
    auto error = Run(ctx, window, gpu, args);
    if (!error.empty()) std::fprintf(stderr, "%s\n", error.c_str());
    Examples_DestroyVulkan(window, ctx);
    return error.empty() ? 0 : 1;
}
