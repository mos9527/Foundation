// Explore raster material coverage, shading and transmission in a procedural gallery and a dense sphere grid.

#include <Renderer/Rasterizer/TAA.hpp>
#include <algorithm>
#include <argh.h>
#include <cmath>
#include <stb_image_write.h>
#include "Materials/Scene.hpp"

namespace
{
    using namespace Materials;
    // Entries starting at triangles match RendererUBO::visibilityDebug.
    constexpr uint32_t kVisibilityFirst = 3;
    constexpr char const* kViews[]{"lit",          "base",   "mip",      "triangles", "instances",
                                   "barycentrics", "facing", "reactive", "program",   "writes"};

    struct Preview
    {
        Settings settings;
        bool av{}, single{}, playing{}, hidden{};
        uint32_t view{};
        TAAConfig taa;
        ExampleFpsCounter fps;

        RendererConfig Config(RHIExtent2D size) const
        {
            RendererConfig cfg{.viewFlags = {},
                               .transparency = av ? RasterTransparency::AVBOIT : RasterTransparency::ForwardReference,
                               .renderExtent = size};
            if (view == 1)
                cfg.viewFlags = ViewFlagsBits::BaseColor;
            if (view == 2)
                cfg.viewFlags = ViewFlagsBits::TextureLOD;
            if (view >= kVisibilityFirst)
                cfg.viewFlags = ViewFlagsBits::VisibilityBuffer;
            return cfg;
        }

        bool Controls(ExampleInputState& input, RHIExtent2D size, bool& home)
        {
            auto& s = settings;
            if (input.KeyPressed(SDLK_H))
                hidden = !hidden;
            if (!hidden)
            {
                Examples_BeginControls(input, 12, 10);
                Examples_PushScale(input, 1);
                Examples_PushColor(input, 107, 241, 209);
                Examples_Text(input, Format("MATERIALS   {:.0f} FPS", fps.Update()));
                Examples_PopColor(input);
            }
            auto button = [&](StringView name, SDL_Keycode key)
            {
                bool clicked = false;
                if (!hidden)
                {
                    // The example HUD uses nine-pixel cells and pads each button on both sides.
                    if (input.uiLastItemX + input.uiLastItemWidth + 8 + 9 * (name.size() + 2) <= size.x)
                        Examples_SameLine(input, 8);
                    clicked = Examples_Button(input, name);
                }
                return clicked || input.KeyPressed(key);
            };
            bool change = false;
            if (button(s.grid ? "[G] Grid" : "[G] Gallery", SDLK_G))
            {
                s.grid = !s.grid;
                s.focus = 0;
                home = change = input.wantResizeOrRebuild = true;
            }
            if (s.grid)
            {
                if (button(Format("[P] {}", kPrograms[uint32_t(s.program)]), SDLK_P))
                {
                    s.program = Program((uint32_t(s.program) + 1) % std::size(kPrograms));
                    change = true;
                }
            }
            else if (button(av ? "[B] AVBOIT" : "[B] Forward", SDLK_B))
            {
                av = !av;
                input.wantResizeOrRebuild = true;
            }
            if (button(Format("[V] {}", kViews[view]), SDLK_V))
            {
                view = (view + 1) % std::size(kViews);
                input.wantResizeOrRebuild = true;
            }
            if (!view && button(single ? "[T] Single" : "[T] TAA", SDLK_T))
            {
                single = !single;
                input.wantResizeOrRebuild = true;
            }
            if (!s.grid && button(playing ? "[Space] Pause" : "[Space] Rotate", SDLK_SPACE))
                playing = !playing;
            if (button("[R] Home", SDLK_R) || input.KeyPressed(SDLK_0))
            {
                input.wantResizeOrRebuild |= s.focus != 0;
                s.focus = 0;
                s.angle = 0;
                playing = false;
                home = change = true;
            }
            if (!s.grid)
                for (uint32_t i = 1; i <= std::size(kSamples); ++i)
                {
                    if (!hidden && i == s.focus)
                        Examples_PushColor(input, 107, 241, 209);
                    bool focus = button(Format("{}", i), SDLK_1 + i - 1);
                    if (!hidden && i == s.focus)
                        Examples_PopColor(input);
                    if (focus)
                    {
                        s.focus = i;
                        home = change = input.wantResizeOrRebuild = true;
                    }
                }
            if (hidden)
                return change;
            int perRow = size.x >= 1410 ? 4 : size.x >= 720 ? 2 : 1;
            int rows = s.grid ? (perRow == 1 ? 2 : 1) : 4 / perRow;
            input.uiY = std::max(input.uiY, int(size.y) - 28 - rows * input.uiLineHeight);
            auto slider = [&](char const* name, float& v, float lo, float hi)
            { change |= Examples_Slider(input, name, v, lo, hi, .01f, "", true, 2); };
            if (!s.grid)
            {
                slider("Alpha", s.opacity, 0, 1);
                if (perRow >= 2)
                    Examples_SameLine(input);
                slider("Cutoff", s.cutoff, 0, 1);
                if (perRow == 4)
                    Examples_SameLine(input);
            }
            slider("Roughness", s.roughness, .06f, 1);
            if (perRow >= 2)
                Examples_SameLine(input);
            slider("Light", s.light, 0, 2);
            Examples_PushColor(input, 157, 180, 202);
            Examples_Text(input,
                          Format("{}  |  H hides controls  |  {}",
                                 s.grid        ? Format("{} columns", s.columns)
                                     : s.focus ? String(kSamples[s.focus - 1])
                                               : String("1-8 isolate a sample"),
                                 size.x >= 1024 ? FExampleOrbitCamera::kControlsText : "Drag orbit | Wheel zoom"));
            Examples_PopColor(input);
            Examples_PopScale(input);
            return change;
        }
    };

    ResourceHandle Setup(Renderer* r, GPUScene& gpu, RendererUBO& ubo, RendererConfig const& cfg,
                         Preview const& preview, ExampleInputState const& input, bool headless, bool capture)
    {
        r->BeginSetup();
        auto resources = CreateGPUSceneRendererResources(r, &gpu);
        RendererOutputs out;
        RasterFeature features[]{TAAFeature(&preview.taa)};
        bool accumulate = !preview.single && !preview.view;
        BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {features, accumulate ? 1u : 0u});
        auto final = Examples_BuildTonemappingPass(r, &ubo, out, !headless);
        ResourceHandle readback = kInvalidHandle;
        if (headless)
            // Keep the same final pass live for profiling without copying the whole frame to the host.
            readback = Examples_ReadbackRGBA8(r, final, capture ? cfg.renderExtent : RHIExtent2D{1, 1});
        else
            RenderUtils::createCSDebugTextPassBackBuffer(r, "Materials controls", Examples_HudLines(input));
        r->EndSetup();
        return readback;
    }

    struct Profile
    {
        struct Pass
        {
            StringView name;
            PassHandle handle;
            Vector<double> ms{GLOBAL_ALLOC};
        };
        Vector<Pass> passes{GLOBAL_ALLOC};
        uint32_t skip{};

        void Start(Renderer* r)
        {
            Vector<Renderer::DebugGraphNode> nodes(GLOBAL_ALLOC);
            Vector<Renderer::DebugGraphEdge> edges(GLOBAL_ALLOC);
            r->DbgGetGraph(nodes, edges);
            passes.push_back({"graph", kInvalidHandle});
            passes.push_back({"Material total", kInvalidHandle});
            for (auto const& node : nodes)
                if (node.used && !node.epilogue && node.name != "Capture color")
                    passes.push_back({node.name, node.handle});
            // BeginExecute exposes timestamps for the previous use of the same sync slot.
            skip = 8 + r->GetFrameSwaps();
        }

        void Frame(Renderer* r)
        {
            r->BeginExecute();
            if (r->GetFrame() >= skip)
            {
                float ns{};
                auto stamps = r->DbgProfilePassTiming(r->GetSync(), ns);
                uint64_t first = UINT64_MAX, last = 0;
                ExampleMaterialTiming material;
                for (size_t i = 2; i < passes.size(); ++i)
                {
                    auto& pass = passes[i];
                    auto j = pass.handle * 2;
                    if (j + 1 >= stamps.size() || !stamps[j] || stamps[j + 1] <= stamps[j])
                        continue;
                    first = std::min(first, stamps[j]);
                    last = std::max(last, stamps[j + 1]);
                    material.Add(pass.name, stamps[j], stamps[j + 1]);
                    pass.ms.push_back((stamps[j + 1] - stamps[j]) * double(ns) * 1e-6);
                }
                CHECK_MSG(last > first, "No GPU pass timings available");
                passes.front().ms.push_back((last - first) * double(ns) * 1e-6);
                if (material.last > material.first)
                    passes[1].ms.push_back((material.last - material.first) * double(ns) * 1e-6);
            }
            r->ExecuteFrame();
            r->EndExecute();
        }

        void Report(Preview const& preview, RHIExtent2D size)
        {
            auto& s = preview.settings;
            Println("Materials,scene,program,columns,focus,view,taa,transparency,width,height,pass,samples,median_ms,"
                    "p95_ms");
            for (auto& [name, handle, t] : passes)
            {
                size_t n = t.size();
                if (!n)
                    continue;
                std::sort(t.begin(), t.end());
                Println("Materials,{},{},{},{},{},{},{},{},{},\"{}\",{},{:.6f},{:.6f}", s.grid ? "grid" : "gallery",
                        s.grid ? kPrograms[uint32_t(s.program)] : "gallery", s.grid ? s.columns : 0, s.focus,
                        kViews[preview.view], !preview.single && !preview.view, preview.av ? "avboit" : "forward",
                        size.x, size.y, name, n, (t[(n - 1) / 2] + t[n / 2]) * .5, t[(n * 95 - 1) / 100]);
            }
        }
    };

    template <size_t N>
    uint32_t Choose(String const& value, char const* const (&names)[N])
    {
        for (uint32_t i = 0; i < N; ++i)
            if (value == names[i])
                return i;
        CHECK_MSG(false, "Unknown material demo option '{}'", value);
        return 0;
    }
} // namespace

int main(int argc, char** argv)
{
    argh::parser args(argc, argv);
    if (args["help"] || args["h"])
    {
        Println("ExampleRenderer_Materials [--scene=gallery|grid] [--focus=1..8] [--columns=2..128]\n"
                "  --program=mixed|standard|unlit  --transparency=forward|avboit  --single  --play\n"
                "  --view=lit|base|mip|triangles|instances|barycentrics|facing|reactive|program|writes\n"
                "  --alpha=0..1  --cutoff=0..1  --roughness=0.06..1  --light=0..2  --angle=degrees\n"
                "  --width=1280  --height=720  --frames=N  --capture=out.png  --test-materials  --bins  --profile\n"
                "  --list-gpus  --gpu=ID");
        return 0;
    }
    Preview preview;
    auto& s = preview.settings;
    String scene, program, view, transparency;
    args("scene", "gallery") >> scene;
    args("program", "mixed") >> program;
    args("view", "lit") >> view;
    args("transparency", "forward") >> transparency;
    CHECK(scene == "gallery" || scene == "grid");
    CHECK(transparency == "forward" || transparency == "avboit");
    s.grid = scene == "grid";
    s.program = Program(Choose(program, Materials::kPrograms));
    preview.av = transparency == "avboit";
    preview.view = Choose(view, kViews);
    preview.single = args["single"];
    preview.playing = args["play"];
    args("focus", 0u) >> s.focus;
    args("columns", s.columns) >> s.columns;
    args("alpha", s.opacity) >> s.opacity;
    args("cutoff", s.cutoff) >> s.cutoff;
    args("light", s.light) >> s.light;
    args("roughness", s.roughness) >> s.roughness;
    float degrees{};
    args("angle", 0.f) >> degrees;
    s.angle = radians(degrees);
    CHECK(s.focus <= std::size(Materials::kSamples) && !(s.focus && s.grid));
    CHECK(s.columns >= 2 && s.columns <= 128 && s.opacity >= 0 && s.opacity <= 1 && s.cutoff >= 0 && s.cutoff <= 1);
    CHECK(s.roughness >= .06f && s.roughness <= 1 && s.light >= 0 && s.light <= 2);
    auto capture = args.params().find("capture");
    bool test = args["test-materials"] || args["test"];
    bool profile = args["profile"];
    bool bins = args["bins"];
    bool output = capture != args.params().end();
    bool headless = output || test || profile || bins;
    RHIExtent2D size;
    args("width", 1280u) >> size.x;
    args("height", 720u) >> size.y;
    CHECK(size.x >= 16 && size.y >= 16 && size.x <= 8192 && size.y <= 8192);
    uint64_t frames{};
    args("frames", profile ? 48u : headless ? (preview.single || preview.view ? 1u : 48u) : 0u) >> frames;
    CHECK(!headless || frames);
    auto* window = headless ? nullptr
                            : SDL_CreateWindow(FOUNDATION_APPLICATION_TITLE("Materials"), int(size.x), int(size.y),
                                               Examples_SDLWindowFlagsVulkan);
    CHECK(headless || window);
    auto ctx = Examples_InitVulkan(window, argc, argv);
    GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, {});
    Materials::Scene samples(gpu);
    if (test)
        Materials::CheckMaterials(ctx, gpu, samples);
    if (bins)
        Materials::InspectBins(ctx, gpu, samples, s, size);
    Profile timings;
    RendererUBO ubo{};
    RendererConfig cfg;
    FExampleOrbitCamera camera;
    ExampleInputState input;
    ResourceHandle readback = kInvalidHandle;
    uint64_t last = SDL_GetTicksNS();
    bool home = true;
    while (window || output || profile)
    {
        auto now = SDL_GetTicksNS();
        float dt = headless ? 1.f / 60 : std::min(.05f, float(now - last) * 1e-9f);
        last = now;
        bool changed = false;
        if (window)
        {
            Examples_BeginFrameInput(input);
            if (Examples_PollEvents(window, ctx, input))
                break;
            size = ctx.renderer->GetSwapchainExtent();
            if (!size.x || !size.y)
                continue;
            changed = preview.Controls(input, size, home);
        }
        bool spinning = preview.playing && !s.grid;
        if (spinning)
            s.angle = std::fmod(s.angle + .55f * dt, two_pi<float>());
        if (spinning || changed || input.wantResizeOrRebuild)
        {
            auto queues = gpu.GetRasterQueueMask();
            bool additive = gpu.HasRasterAdditive();
            samples.Submit(gpu, s);
            input.wantResizeOrRebuild |= queues != gpu.GetRasterQueueMask() || additive != gpu.HasRasterAdditive();
        }
        if (input.wantResizeOrRebuild)
        {
            if (window)
                Examples_ResetRenderer(ctx);
            auto extent = window ? Examples_RenderExtent(size) : size;
            home |= cfg.renderExtent != extent;
            cfg = preview.Config(extent);
            ubo.visibilityDebug = preview.view >= kVisibilityFirst ? preview.view - kVisibilityFirst : 0;
            readback = Setup(ctx.renderer.get(), gpu, ubo, cfg, preview, input, headless, output);
            if (profile)
            {
                timings.Start(ctx.renderer.get());
                frames += timings.skip;
            }
            input.wantResizeOrRebuild = false;
            changed = true;
        }
        if (home)
            camera = Materials::Home(s, float(size.x) / size.y);
        if (home || changed)
            ubo.accumulatedFrames = 0;
        home = false;
        // Screen-space TAA needs a short history while moving. At rest, average stochastic coverage unclamped.
        bool moving = (window && camera.Update(input, dt)) || spinning;
        preview.taa.historyWeight = moving ? .7f : .99f;
        preview.taa.neighborhoodClamp = moving;
        auto* r = ctx.renderer.get();
        gpu.UpdateUBO(ubo);
        Examples_UpdateCameraUBO(ubo, r, camera, cfg);
        auto frame = r->GetFrame();
        if (window)
            Examples_NewFrame(window, ctx);
        else if (profile)
            timings.Frame(r);
        else
            Examples_NewFrame(r);
        if (r->GetFrame() == frame)
            continue;
        ++ubo.accumulatedFrames;
        if (frames && --frames == 0)
        {
            if (profile)
                timings.Report(preview, size);
            if (output)
            {
                r->WaitForFrame();
                auto* bytes = r->DerefResource(readback).Get<RHIBuffer*>()->Map<unsigned char>();
                CHECK(stbi_write_png(capture->second.c_str(), size.x, size.y, 4, bytes, 0));
            }
            break;
        }
    }
    Examples_DestroyVulkan(window, ctx);
    return 0;
}
