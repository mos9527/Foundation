#define SDL_MAIN_HANDLED
#define FOUNDATION_EXAMPLES_IMPLEMENTATION
#include <Renderer/Rasterizer.hpp>
#include <Renderer/Shaders/MaterialBins.h>
#include <glm/gtc/packing.hpp>
#include "Scene.hpp"

namespace Materials
{
    namespace
    {
        // Leave partial workgroups at both edges. No jitter or history filtering in the checks.
        constexpr RHIExtent2D kExtent{513, 289};
        constexpr uint32_t kPixels = kExtent.x * kExtent.y;

        template <typename T>
        T const* Read(Renderer* r, ResourceHandle handle)
        {
            return r->DerefResource(handle).Get<RHIBuffer*>()->Map<T>();
        }

        ResourceHandle Readback(Renderer* r, ResourceHandle src, size_t bytes)
        {
            auto dst = r->CreateResource("Material bin readback",
                                         RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Readback,
                                                                    .hostAccess = RHIResourceHostAccess::ReadWrite,
                                                                    .coherent = true},
                                                       .usage = RHIBufferUsageBits::TransferDestination,
                                                       .size = bytes});
            r->CreatePass(
                "Capture material bins", RHIDeviceQueueType::Graphics, 0u,
                [=](PassHandle p, Renderer* g)
                {
                    g->MakePassUncullable(p);
                    g->BindBufferCopySrc(p, src);
                    g->BindBufferCopyDst(p, dst);
                },
                [=](PassHandle, Renderer* g, RHICommandList* cmd)
                {
                    cmd->CopyBuffer(g->DerefResource(src).Get<RHIBuffer*>(), g->DerefResource(dst).Get<RHIBuffer*>(),
                                    {{{.size = bytes}}});
                });
            return dst;
        }

        struct Bins
        {
            RHIExtent2D extent, grid;
            uint32_t capacity;
            ResourceHandle counts, commands, tiles, writes, visibility;

            void Capture(Renderer* r, RHIExtent2D size, RasterMaterialCapture const& src)
            {
                extent = size;
                grid = (size + 7u) / 8u;
                capacity = grid.x * grid.y;
                counts = Readback(r, src.counts, kRasterProgramCount * sizeof(uint32_t));
                commands = Readback(r, src.commands, kRasterProgramCount * 3 * sizeof(uint32_t));
                tiles = Readback(r, src.tiles, kRasterProgramCount * capacity * sizeof(MaterialTile));
                writes = Examples_ReadbackRGBA8(r, src.writes, size);
                visibility = Examples_ReadbackRGBA8(r, src.visibility, size);
            }

            void Check(Renderer* r, GPUScene const& gpu, uint32_t const* ids, bool report = false) const
            {
                auto count = Read<uint32_t>(r, counts);
                auto args = Read<uint32_t>(r, commands);
                auto list = Read<MaterialTile>(r, tiles);
                auto resolved = Read<uint32_t>(r, writes);
                auto visible = Read<uint32_t>(r, visibility);
                Vector<uint32_t> programs(GLOBAL_ALLOC);
                for (uint32_t i = 0; i < gpu.GetInstanceCount(); ++i)
                {
                    uint32_t index = gpu.GetInstance(i).materialIndex;
                    bool unlit = index < gpu.GetMaterialCount() && gpu.GetMaterial(index).unlit;
                    programs.push_back(unlit ? kRasterUnlit : kRasterStandard);
                }

                // Reconstruct the expected lane masks independently, using visibility for coverage
                // and the CPU instance table for program ownership. List order is GPU-dependent.
                Vector<uint64_t> masks(GLOBAL_ALLOC);
                masks.resize(capacity * kRasterProgramCount);
                uint32_t pixels = 0;
                for (uint32_t y = 0, i = 0; y < extent.y; ++y)
                    for (uint32_t x = 0; x < extent.x; ++x, ++i)
                    {
                        if (!visible[i])
                        {
                            CHECK(ids[i] == UINT32_MAX && resolved[i] == 0);
                            continue;
                        }
                        ++pixels;
                        CHECK(ids[i] < programs.size());
                        auto program = programs[ids[i]];
                        CHECK_MSG(resolved[i] == (1u | (program << 16)), "Wrong writer at ({}, {}), got {}", x, y,
                                  resolved[i]);
                        masks[program * capacity + (y / 8) * grid.x + x / 8] |= uint64_t(1) << (8 * (y % 8) + x % 8);
                    }
                uint32_t visits = 0, occupied = 0;
                for (uint32_t i = 0; i < capacity; ++i)
                    occupied += (masks[i] | masks[capacity + i]) != 0;
                for (uint32_t program = 0; program < kRasterProgramCount; ++program)
                {
                    uint32_t n = count[program];
                    CHECK(n <= capacity);
                    CHECK(args[0] == (n <= 65535 ? n : kMaterialDispatchWidth));
                    CHECK(args[1] == (n <= 65535 ? 1 : (n + kMaterialDispatchWidth - 1) / kMaterialDispatchWidth));
                    CHECK(args[2] == 1);
                    args += 3;
                    visits += n;
                    for (uint32_t i = 0; i < n; ++i)
                    {
                        auto tile = list[program * capacity + i];
                        auto x = tile.xy & 65535u, y = tile.xy >> 16;
                        CHECK(x < grid.x && y < grid.y);
                        auto& expected = masks[program * capacity + y * grid.x + x];
                        CHECK(expected && expected == (tile.lanesLo | (uint64_t(tile.lanesHi) << 32)));
                        expected = 0;
                    }
                }
                for (auto mask : masks)
                    CHECK(!mask);
                if (report)
                    Println(
                        "Materials bins {}x{} standard={} unlit={} empty={} extra_visits={} pixels={} active={:.2f}%",
                        extent.x, extent.y, count[0], count[1], capacity - occupied, visits - occupied, pixels,
                        visits ? 100.0 * pixels / (64.0 * visits) : 0.);
            }
        };

        struct Capture
        {
            Renderer* r;
            RendererUBO ubo{};
            bool picking{true};
            RasterMaterialCapture capture;
            Bins bins;
            RendererConfig cfg;
            ResourceHandle ids, picked, base, normal, diffuse, specular;

            Capture(Renderer* r, GPUScene& gpu, bool grid, RasterTransparency mode) :
                r(r), cfg{.viewFlags = {},
                          .temporalReconstruction = true,
                          .transparency = mode,
                          .materialCapture = &capture,
                          .rasterPickActive = grid ? nullptr : &picking,
                          .renderExtent = kExtent}
            {
                r->BeginSetup();
                auto resources = CreateGPUSceneRendererResources(r, &gpu);
                RendererOutputs out;
                BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
                bins.Capture(r, kExtent, capture);
                ids = Examples_ReadbackRGBA8(r, out.instanceID, kExtent);
                if (grid)
                    base = Examples_ReadbackRGBA8(r, out.baseColorRoughness, kExtent);
                else
                    picked = Examples_ReadbackRGBA8(r, out.pickInstanceID, kExtent);
                normal = Examples_ReadbackRGBA8(r, out.normalMetallic, kExtent);
                diffuse = Examples_ReadbackColor(r, out.diffuse, kExtent, 8);
                specular = Examples_ReadbackColor(r, out.specular, kExtent, 8);
                r->EndSetup();
            }

            void Draw(GPUScene& gpu, Settings const& s)
            {
                auto camera = Home(s, float(kExtent.x) / kExtent.y);
                gpu.UpdateUBO(ubo);
                Examples_UpdateCameraUBO(ubo, r, camera, cfg);
                Examples_NewFrame(r);
                r->WaitForFrame();
                bins.Check(r, gpu, Read<uint32_t>(r, ids), s.grid);
            }
        };

        void CheckGallery(ExampleVulkanContext& ctx, GPUScene& gpu, Scene const& scene, RasterTransparency mode)
        {
            Settings s{.cutoff = .2f};
            scene.Submit(gpu, s);
            CHECK(gpu.HasRasterAdditive());
            for (uint32_t i = 0; i < gpu.GetInstanceCount(); ++i)
            {
                auto queue = i == 4 || i == 5 ? RasterQueue::Transparency
                    : i == 6 || i == 7        ? RasterQueue::Transmission
                                              : RasterQueue::Opaque;
                CHECK(gpu.GetInstance(i).rasterQueue == queue);
            }
            auto* r = ctx.renderer.get();
            Capture capture(r, gpu, false, mode);
            auto measure = [&]
            {
                capture.Draw(gpu, s);
                auto ids = Read<uint32_t>(r, capture.ids);
                auto picked = Read<uint32_t>(r, capture.picked);
                auto normals = Read<uint32_t>(r, capture.normal);
                auto d = Read<uint16_t>(r, capture.diffuse);
                auto f = Read<uint16_t>(r, capture.specular);
                struct Stats
                {
                    uint32_t hits[8]{}, reactive{};
                    double red[2]{}, blue[2]{};
                } stats;
                for (uint32_t i = 0; i < kPixels; ++i)
                {
                    uint32_t id = ids[i];
                    CHECK(id < 4 || id > 7);
                    if (picked[i] < 8)
                        ++stats.hits[picked[i]];
                    if (normals[i] >> 30)
                    {
                        CHECK(id == 2);
                        ++stats.reactive;
                    }
                    auto channel = [&](int c)
                    { return glm::unpackHalf1x16(d[4 * i + c]) + glm::unpackHalf1x16(f[4 * i + c]); };
                    if (id < 2)
                        stats.red[id] += channel(0);
                    // The opaque IDs behind the two transparent shells stay fixed as opacity changes.
                    if (id == 10 || id == 11)
                        stats.blue[id - 10] += channel(2);
                }
                return stats;
            };
            auto initial = measure();
            for (auto count : initial.hits)
                CHECK(count > 100);
            CHECK(initial.reactive > 100);
            s.cutoff = .8f;
            scene.Submit(gpu, s);
            auto cut = measure();
            for (auto i : {3, 7})
                CHECK(cut.hits[i] > 100 && cut.hits[i] < initial.hits[i]);
            s.opacity = 0;
            scene.Submit(gpu, s);
            auto clear = measure();
            CHECK(clear.hits[4] == 0 && clear.hits[5] == 0);
            CHECK(cut.blue[0] > clear.blue[0] && cut.blue[1] > clear.blue[1]);
            s.light = 0;
            scene.Submit(gpu, s);
            auto dark = measure();
            CHECK(clear.red[0] > dark.red[0] && dark.red[1] > 0 && clear.red[1] == dark.red[1]);
            Println("Materials {} reactive={} discard={}->{} cutout_glass={}->{}",
                    mode == RasterTransparency::AVBOIT ? "AVBOIT" : "Forward", initial.reactive, initial.hits[3],
                    cut.hits[3], initial.hits[7], cut.hits[7]);
            Examples_ResetRenderer(ctx);
        }

        void CheckGrid(ExampleVulkanContext& ctx, GPUScene& gpu, Scene const& scene)
        {
            Settings s{.grid = true, .program = Program::Standard};
            scene.Submit(gpu, s);
            auto* r = ctx.renderer.get();
            Capture capture(r, gpu, true, RasterTransparency::ForwardReference);
            struct Reference
            {
                uint32_t id, base;
                uint64_t diffuse, specular;
            };
            Vector<Reference> ref(GLOBAL_ALLOC);
            ref.resize(kPixels);
            Vector<uint8_t> visible(GLOBAL_ALLOC);
            visible.resize(gpu.GetInstanceCount());
            constexpr uint32_t pitch = (kExtent.x + 7) / 8;
            Array<uint8_t, pitch*((kExtent.y + 7) / 8)> tiles{};
            for (auto program : {Program::Standard, Program::Unlit, Program::Mixed})
            {
                if (program != s.program)
                {
                    s.program = program;
                    scene.Submit(gpu, s);
                }
                capture.Draw(gpu, s);
                auto ids = Read<uint32_t>(r, capture.ids);
                auto base = Read<uint32_t>(r, capture.base);
                auto normal = Read<uint32_t>(r, capture.normal);
                auto d = Read<uint64_t>(r, capture.diffuse);
                auto f = Read<uint64_t>(r, capture.specular);
                for (uint32_t i = 0; i < kPixels; ++i)
                {
                    auto& p = ref[i];
                    if (program == Program::Standard)
                        p = {ids[i], base[i], d[i], f[i]};
                    CHECK(p.id == ids[i] && p.base == base[i]);
                    if (p.id == UINT32_MAX)
                    {
                        CHECK(base[i] == 0 && normal[i] == 0);
                        continue;
                    }
                    CHECK(p.id < gpu.GetInstanceCount());
                    bool unlit = (p.id % s.columns + p.id / s.columns) & 1;
                    bool expect = program == Program::Mixed ? unlit : program == Program::Unlit;
                    CHECK((((normal[i] >> 20) & 1023) == 1) == expect);
                    // Assemble the expected checkerboard from two independently rendered single-program frames.
                    if (program == Program::Unlit && unlit)
                    {
                        p.diffuse = d[i];
                        p.specular = f[i];
                    }
                    if (program == Program::Mixed)
                    {
                        visible[p.id] = 1;
                        CHECK_MSG(p.diffuse == d[i] && p.specular == f[i], "Mixed shading mismatch at ({}, {})",
                                  i % kExtent.x, i / kExtent.x);
                        tiles[i / kExtent.x / 8 * pitch + (i % kExtent.x) / 8] |= unlit ? 2 : 1;
                    }
                }
            }
            for (auto hit : visible)
                CHECK(hit);
            uint32_t counts[4]{};
            for (auto mask : tiles)
                ++counts[mask];
            CHECK(counts[0] && counts[1] && counts[2] && counts[3]);
            Println("Materials grid {}x{} 8x8 tiles empty={} standard={} unlit={} mixed={}", kExtent.x, kExtent.y,
                    counts[0], counts[1], counts[2], counts[3]);
            // A mesh can outlive its material. Preserve its pick ID without reading the null binding table.
            auto missing = gpu.BeginScene(1, 0, 1);
            missing.lights[0] = {.flags = kGSLightTypeEnvironment};
            missing.instances[0] = {.materialIndex = UINT32_MAX, .resourceIndex = scene.sphere.index};
            gpu.EndScene(missing, 0u);
            capture.Draw(gpu, s);
            CHECK(Read<uint32_t>(r, capture.ids)[kPixels / 2] == 0);
            CHECK(Read<uint32_t>(r, capture.base)[kPixels / 2] == 0xffff00ff);
            Examples_ResetRenderer(ctx);
        }
    } // namespace

    void InspectBins(ExampleVulkanContext& ctx, GPUScene& gpu, Scene const& scene, Settings const& s, RHIExtent2D size,
                     bool stress)
    {
        auto camera = Home(s, float(size.x) / size.y);
        if (stress)
        {
            // Cover the entire view with two programs. Five-pixel perforations expose the rear plate
            // in every tile, so both lists must fill to capacity, including a partial final dispatch row.
            auto tables = gpu.BeginScene(2, 2, 1);
            tables.lights[0] = {.flags = kGSLightTypeEnvironment};
            for (uint32_t i = 0; i < 2; ++i)
            {
                tables.instances[i] = {.transform = {0, 0, -float(i)},
                                       .scale = {16, 16, 1},
                                       .materialIndex = i,
                                       .resourceIndex = scene.plane.index};
                tables.materials[i] = {.baseColorFactor = float4(1), .unlit = i};
            }
            auto& front = tables.materials[0];
            front.alphaMode = GSAlphaMode::Discard;
            front.baseColorTexture = scene.perforation.index;
            front.baseColorUV.scale = (16.f * size.x / (10.5f * 5)) / float2(24, 14);
            gpu.EndScene(tables, 0u);
        }
        else
            scene.Submit(gpu, s);

        auto* r = ctx.renderer.get();
        RendererUBO ubo{};
        RasterMaterialCapture capture;
        RendererConfig cfg{
            .viewFlags = {}, .materialCapture = &capture, .renderExtent = size, .forceTextureLOD0 = stress};
        r->BeginSetup();
        auto resources = CreateGPUSceneRendererResources(r, &gpu);
        RendererOutputs out;
        BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
        Bins bins;
        bins.Capture(r, size, capture);
        auto ids = Examples_ReadbackRGBA8(r, out.instanceID, size);
        r->EndSetup();
        auto draw = [&]
        {
            gpu.UpdateUBO(ubo);
            Examples_UpdateCameraUBO(ubo, r, camera, cfg);
            Examples_NewFrame(r);
            r->WaitForFrame();
            bins.Check(r, gpu, Read<uint32_t>(r, ids), true);
        };
        draw();
        if (stress)
        {
            auto counts = Read<uint32_t>(r, bins.counts);
            CHECK(bins.capacity > 65535 && counts[0] == bins.capacity && counts[1] == bins.capacity);
            auto empty = gpu.BeginScene(0, 0, 1);
            empty.lights[0] = {.flags = kGSLightTypeEnvironment};
            gpu.EndScene(empty, 0u);
            draw();
            counts = Read<uint32_t>(r, bins.counts);
            CHECK(!counts[0] && !counts[1]);
        }
        Examples_ResetRenderer(ctx);
    }

    void CheckMaterials(ExampleVulkanContext& ctx, GPUScene& gpu, Scene const& scene)
    {
        CheckGallery(ctx, gpu, scene, RasterTransparency::ForwardReference);
        CheckGallery(ctx, gpu, scene, RasterTransparency::AVBOIT);
        CheckGrid(ctx, gpu, scene);
        InspectBins(ctx, gpu, scene, {.grid = true}, {2056, 2048}, true);
        Println("Materials checks passed");
    }
} // namespace Materials
