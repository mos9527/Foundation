#define SDL_MAIN_HANDLED
#define FOUNDATION_EXAMPLES_IMPLEMENTATION
#include "Scene.hpp"
#include <Resource/Texture.hpp>
#include <algorithm>
#include <cmath>
#include <stb_easy_font.h>

namespace Materials
{
    namespace
    {
        constexpr float3 kX{1, 0, 0}, kY{0, 1, 0}, kZ{0, 0, 1};
        constexpr float kDistance = 24, kPitch = 2.5f, kBoardDepth = 1.08f;
        constexpr int kCell = 512, kWidth = 5 * kCell, kHeight = 3 * kCell;

        float3 Center(uint32_t sample) { return {(float(sample % 4) - 1.5f) * kPitch, sample < 4 ? 1.25f : -1.25f, 0}; }

        GeometryHandle Upload(GPUScene& gpu, FImportedMesh mesh)
        {
            mesh.Optimize();
            mesh.ClusterizeDAG();
            mesh.Quantize();
            GeometryHandle handle;
            CHECK(gpu.Upload(mesh, handle) == GPUScene::Result::Ready);
            return handle;
        }

        GeometryHandle Sphere(GPUScene& gpu, uint32_t segments)
        {
            auto mesh = Examples_MakeSphereMesh(1, segments, segments / 2);
            // The shared latitude mesh winds inward. Draw just the front interface of each shell.
            auto& indices = mesh.lods[0].indices;
            for (size_t i = 0; i < indices.size(); i += 3)
                std::swap(indices[i + 1], indices[i + 2]);
            return Upload(gpu, std::move(mesh));
        }

        GeometryHandle PlateMesh(GPUScene& gpu)
        {
            // Extend the edge texels outside the chart. In close-up the same UVs select a single cell.
            FImportedMesh mesh(GLOBAL_ALLOC);
            auto& indices = mesh.lods.emplace_back(GLOBAL_ALLOC).indices;
            constexpr float p[]{-8, -.5f, .5f, 8};
            constexpr float uv[]{.004f, 0, 1, .996f};
            for (uint32_t y = 0; y < 4; ++y)
                for (uint32_t x = 0; x < 4; ++x)
                {
                    mesh.vertices.push_back({{p[x], -p[y], 0}, kZ, kX, 1, {uv[x], uv[y]}});
                    uint32_t a = 4 * y + x;
                    if (x && y)
                        indices.insert(indices.end(), {a - 5, a - 1, a - 4, a - 4, a - 1, a});
                }
            return Upload(gpu, std::move(mesh));
        }

        FTexture Image(int w, int h)
        {
            FTexture image(GLOBAL_ALLOC);
            image.Initialize(RHIResourceFormat::R8G8B8A8Srgb, RHITextureDimension::E2D, w, h);
            image.bytes.resize(image.GetSize());
            return image;
        }

        void Pixel(FTexture& image, int x, int y, float3 rgb, float alpha = 1)
        {
            size_t offset = (size_t(y) * image.GetWidth() + x) * 4;
            auto color = clamp(float4(rgb, alpha * 255.f), 0.f, 255.f);
            for (int i = 0; i < 4; ++i)
                image.bytes[offset + i] = uint8_t(color[i] + .5f);
        }

        TextureHandle Upload(GPUScene& gpu, FTexture& image, char const* name, bool opaque)
        {
            image.GenerateMips();
            TextureHandle handle;
            auto blobs = image.BlobReader();
            CHECK(gpu.UploadMaterialTexture(blobs, SerializedFromTexture(image), handle, name, opaque) ==
                  GPUScene::Result::InProgress);
            gpu.Join();
            return handle;
        }

        // Print on the physical backing plate so captures and interactive views share the same labels.
        void Label(FTexture& image, int cx, int y, String name)
        {
            struct Vertex
            {
                float x, y, z;
                unsigned char color[4];
            };
            Array<Vertex, 1024> vertices;
            stb_easy_font_spacing(1);
            constexpr int scale = 4;
            int x = cx - scale * stb_easy_font_width(name.data()) / 2;
            int quads = stb_easy_font_print(0, 0, name.data(), nullptr, vertices.data(), sizeof(vertices));
            for (int i = 0; i < quads; ++i)
            {
                auto v = vertices.data() + 4 * i;
                for (int j = int(v[0].y) * scale; j < int(v[2].y) * scale; ++j)
                    for (int k = int(v[0].x) * scale; k < int(v[2].x) * scale; ++k)
                        Pixel(image, x + k, y + j, {165, 188, 210});
            }
        }

        TextureHandle Backplate(GPUScene& gpu)
        {
            auto plate = Image(kWidth, kHeight);
            for (int y = 0; y < kHeight; ++y)
                for (int x = 0; x < kWidth; ++x)
                {
                    float light = 1.f - .65f * float(y) / kHeight;
                    Pixel(plate, x, y, float3(16, 23, 36) + light * float3(20, 24, 30));
                }
            for (uint32_t i = 0; i < std::size(kSamples); ++i)
            {
                int cx = (1 + i % 4) * kCell, cy = (1 + i / 4) * kCell - 41;
                for (int y = -209; y <= 209; ++y)
                    for (int x = -209; x <= 209; ++x)
                    {
                        float r = length(float2(x, y));
                        if (r > 209)
                            continue;
                        float key = std::clamp(.5f - (x + y) / 600.f, 0.f, 1.f);
                        float3 c = float3(12, 18, 28) + key * float3(18, 20, 24);
                        // The two refractive samples share a diagonal registration pattern.
                        if (i >= 6 && r < 192)
                        {
                            float t = float(x * 2 + y) / 155;
                            c = mix(float3(210, 72, 28), float3(205, 202, 157), float(fract(t) > .48f));
                            if (fract(t) < .12f)
                                c = {22, 30, 44};
                        }
                        if (r > 194)
                            c = {10, 15, 24};
                        if (r > 199 && r < 207)
                            c = float3(21, 28, 38) + key * float3(58, 62, 70);
                        if (r > 205 && r < 207)
                            c += key * float3(29, 33, 35);
                        Pixel(plate, cx + x, cy + y, c);
                    }
                Label(plate, cx, cy + 224, kSamples[i]);
            }
            return Upload(gpu, plate, "Material labels and refraction chart", true);
        }

        uint32_t Rows(uint32_t columns) { return (columns * 9 + 15) / 16; }
    } // namespace

    FExampleOrbitCamera Home(Settings const& s, float aspect)
    {
        float3 center = s.grid ? float3(0) : float3(0, -.2f, 0);
        float w = s.focus ? 1.4f : 5.25f;
        float h = s.focus ? 1.45f : s.grid ? w * Rows(s.columns) / s.columns : 2.95f;
        return {.center = center,
                .radius = kDistance,
                .rot = quat(0, 0, 0, 1),
                .fovY = 2.f * std::atan(std::max(h, w / aspect) / kDistance)};
    }

    Scene::Scene(GPUScene& gpu)
    {
        sphere = Sphere(gpu, 96);
        bead = Sphere(gpu, 24);
        plane = PlateMesh(gpu);
        board = Backplate(gpu);
        auto paint = Image(1024, 512), holes = Image(1024, 512), lines = Image(1024, 512);
        for (int y = 0; y < 512; ++y)
            for (int x = 0; x < 1024; ++x)
            {
                float u = (x + .5f) / 1024, v = (y + .5f) / 512;
                float band = std::abs(v - .43f);
                bool stripe = band < .037f || (band > .055f && band < .064f);
                Pixel(paint, x, y, stripe ? float3(252, 220, 148) : float3(240, 77, 36));

                // Both coverage modes sample the same continuous alpha ramp around each opening.
                float row = v * 14;
                float2 cell = fract(float2(u * 24 + .5f * std::floor(row), row)) - .5f;
                float a = smoothstep(.12f, .5f, length(cell));
                Pixel(holes, x, y, {255, 255, 255}, a);

                float phase = two_pi<float>() * u;
                float d = std::abs(fract(9 * v + .7f * std::sin(3 * phase + 9 * v)) - .5f);
                float intensity = .16f * std::exp(-7 * d) + .84f * std::exp(-800 * d * d);
                Pixel(lines, x, y, mix(float3(12, 87, 255), float3(84, 255, 237), v), intensity);
            }
        enamel = Upload(gpu, paint, "Racing stripes", true);
        perforation = Upload(gpu, holes, "Graded perforations", false);
        glow = Upload(gpu, lines, "Luminous waves", false);
    }

    void Scene::Submit(GPUScene& gpu, Settings const& s) const
    {
        uint32_t rows = Rows(s.columns);
        bool core = s.focus >= 3 && s.focus <= 6;
        uint32_t count = s.grid ? rows * s.columns : s.focus ? 2u + uint32_t(core) : 13u;
        auto scene = gpu.BeginScene(count, s.grid ? 8 : 11, 4);
        auto m = scene.materials;
        scene.lights[0] = {.flags = kGSLightTypeEnvironment, .color = {.075f, .10f, .16f}, .power = 1};
        scene.lights[1] = {.flags = kGSLightTypeDirectional,
                           .color = {1, .89f, .74f},
                           .power = 3.2f * s.light,
                           .direction = normalize(float3(.75f, -1, -.6f))};
        scene.lights[2] = {.flags = kGSLightTypeDirectional,
                           .color = {.48f, .72f, 1},
                           .power = 1.25f * s.light,
                           .direction = normalize(float3(-1, -.16f, -.32f))};
        scene.lights[3] = {.flags = kGSLightTypeDirectional,
                           .color = {.50f, .73f, 1},
                           .power = 5.f * s.light,
                           .direction = normalize(float3(-.26f, -.8f, .85f))};
        if (s.grid)
        {
            auto objects = scene.instances;
            // Keep positions, instance IDs, material count and albedos fixed across all three runs.
            constexpr float3 colors[]{{.95f, .12f, .035f}, {.95f, .55f, .075f}, {.02f, .66f, .54f}, {.12f, .3f, .88f}};
            for (uint32_t i = 0; i < m.size(); ++i)
                m[i] = {.baseColorFactor = float4(colors[i / 2], 1),
                        .roughnessFactor = s.roughness,
                        .unlit = uint32_t(s.program == Program::Unlit || (s.program == Program::Mixed && (i & 1)))};
            float pitch = 10.f / s.columns;
            for (uint32_t i = 0; i < objects.size(); ++i)
            {
                uint32_t x = i % s.columns, y = i / s.columns;
                auto p = float2(x, y) + .5f - .5f * float2(s.columns, rows);
                objects[i] = {.transform = float3(p * pitch, 0),
                              .scale = float3(.475f * pitch),
                              .materialIndex = 2 * ((x / 2 + y) % 4) + ((x + y) & 1),
                              .resourceIndex = bead.index};
            }
        }
        else
        {
            Array<GSInstance, 13> objects;
            for (uint32_t i = 0; i < std::size(kSamples); ++i)
            {
                objects[i] = {.transform = Center(i),
                              .rotation = angleAxis(-.42f, kZ) * angleAxis(s.angle, kY),
                              .scale = float3(.9f),
                              .materialIndex = i,
                              .resourceIndex = sphere.index};
                m[i] = {.baseColorFactor = float4(1), .roughnessFactor = s.roughness, .ior = 1.5f};
            }
            m[0].baseColorTexture = m[1].baseColorTexture = enamel.index;
            m[1].unlit = 1;
            m[2].baseColorTexture = perforation.index;
            m[2].baseColorFactor = {.04f, .76f, .58f, 1};
            m[3] = m[2];
            m[3].alphaMode = GSAlphaMode::Discard;
            m[3].alphaCutoff = s.cutoff;
            m[4].baseColorFactor = {.055f, .46f, .95f, s.opacity};
            m[4].alphaMode = GSAlphaMode::Blended;
            m[5].baseColorTexture = glow.index;
            m[5].baseColorFactor = {2, 2, 2, s.opacity};
            m[5].alphaMode = GSAlphaMode::Additive;
            m[5].unlit = 1;
            m[5].cullMode = GSCullMode::None;
            m[6].baseColorFactor = {.69f, .94f, 1, 1};
            m[6].transmissionFactor = .98f;
            m[6].ior = 1.7f;
            m[7] = m[6];
            m[7].alphaMode = GSAlphaMode::Discard;
            m[7].alphaCutoff = s.cutoff;
            m[7].baseColorTexture = perforation.index;
            // Opaque cores behind the four shells expose coverage and additive attenuation.
            m[8] = {.baseColorFactor = {.028f, .048f, .145f, 1}, .metallicFactor = .45f, .roughnessFactor = .36f};
            m[9] = {.baseColorFactor = {1, .36f, .028f, 1}, .roughnessFactor = .3f};
            for (uint32_t i = 2; i <= 5; ++i)
                objects[6 + i] = {.transform = Center(i),
                                  .scale = float3(i == 4 ? .55f : .78f),
                                  .materialIndex = i == 4 ? 9u : 8u,
                                  .resourceIndex = sphere.index};
            m[10] = {.baseColorTexture = board.index, .baseColorFactor = float4(1), .unlit = 1};
            float scale = kPitch * (1 + kBoardDepth / kDistance);
            objects[12] = {.transform = {0, -.2f, -kBoardDepth},
                           .scale = {5 * scale, 3 * scale, 1},
                           .materialIndex = 10,
                           .resourceIndex = plane.index};
            if (s.focus)
            {
                uint32_t i = s.focus - 1;
                scene.instances[0] = objects[i];
                scene.instances[0].transform = {};
                if (core)
                {
                    scene.instances[1] = objects[6 + i];
                    scene.instances[1].transform = {};
                }
                m[10].baseColorUV.scale = 1.f / float2(5, 3);
                m[10].baseColorUV.offset = (float2(i % 4, i / 4) + .5f) * m[10].baseColorUV.scale;
                scene.instances.back() = objects[12];
                scene.instances.back().scale = {scale, scale, 1};
            }
            else
                std::copy(objects.begin(), objects.end(), scene.instances.begin());
        }
        gpu.EndScene(scene, 0u);
    }
} // namespace Materials
