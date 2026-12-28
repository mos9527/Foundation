#define SDL_MAIN_HANDLED
#define FOUNDATION_EXAMPLES_IMPLEMENTATION
#include <Renderer/Rasterizer.hpp>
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

        struct Capture
        {
            Renderer* r;
            RendererUBO ubo{};
            bool picking{true};
            RendererConfig cfg;
            ResourceHandle ids, picked, base, normal, diffuse, specular;

            Capture(Renderer* r, GPUScene& gpu, bool grid, RasterTransparency mode) :
                r(r), cfg{.viewFlags = {},
                          .temporalReconstruction = true,
                          .transparency = mode,
                          .rasterPickActive = grid ? nullptr : &picking,
                          .renderExtent = kExtent}
            {
                r->BeginSetup();
                auto resources = CreateGPUSceneRendererResources(r, &gpu);
                RendererOutputs out;
                BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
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
            Examples_ResetRenderer(ctx);
        }
    } // namespace

    void CheckMaterials(ExampleVulkanContext& ctx, GPUScene& gpu, Scene const& scene)
    {
        CheckGallery(ctx, gpu, scene, RasterTransparency::ForwardReference);
        CheckGallery(ctx, gpu, scene, RasterTransparency::AVBOIT);
        CheckGrid(ctx, gpu, scene);
        Println("Materials checks passed");
    }
} // namespace Materials
