// The Cornell room opens with froxel fog. --scene=plumes retains the original outdoor test.
// --preset=mixed|bounce|emitter|glow, --march, --transparency=none|stochastic|forward|avboit
// Raster bakes APV on demand. --apv-quality=high|fast, --apv-samples=N, --apv-load=file, --apv-save=file.
// --no-apv disables the field. --no-fog-apv keeps it on opaque surfaces.

// --source=static|dynamic|mixed, --frame=0.5, --fps=4. --density-dds accepts a 3D DDS or
// a directory of lexically ordered frames. Captures hold the requested frame while accumulating.
// --nvdb=file-or-directory bakes float density on the CPU. --grid selects a grid, --bake-res caps the longest axis.
// --capture=image.png renders offscreen. --mode=progressive|realtime|raster,
// --samples is the capture target. Preview: --fog-scale=25 (1-100 percent), --view-steps, --shadow-steps.
// --self-shadowing attenuates direct light inside each volume in all three modes.
// --froxel [--tile=16 --slices=64 --range=48 --grid-view=0 --slice=0 --slab], --test-froxel, --test-cornell.
// --fog-start=0 --no-fog-temporal --fog-miss-samples=2 --linear-fog --test-froxel-history.
// --raster-fog-lights=0 (all), 1 (light sampler, default), 2 (sun only). --uniform-lights bypasses Light BVH.
// --fog-budget=384 (MiB) --depth-scale=32 --no-fog-cull --no-occlusion --test-froxel-depth.
// Raster supports --no-ray-shadows and --oit-grid-shading with AVBOIT.
// Progressive: --spp (per frame), --bounces, --fog-shadow-samples.
// --emission scales a warm glow. --no-lights turns off the sun and environment. --albedo scales scattering (0..1).
#include <Asset/Importer/Volume.hpp>
#include <Renderer/FogVolume.hpp>
#include <Renderer/Froxel/Grid.hpp>
#include <Renderer/GPUScene.hpp>
#include <Renderer/Rasterizer/TAA.hpp>
#include <Resource/Texture.hpp>
#include <argh.h>
#include <cstring>
#include <filesystem>
#include <glm/gtc/noise.hpp>
#include <glm/gtc/packing.hpp>
#include <stb_image_write.h>
#include "Examples.hpp"
#include "VolumeCornell.hpp"

namespace
{
    constexpr int kWidth = 64, kHeight = 96, kDepth = 64, kBakeFrames = 8;
    enum class Source
    {
        Static,
        Dynamic,
        Mixed
    };

    float SmokeDensity(int x, int y, int z, float3 drift)
    {
        float h = (y + 0.5f) / float(kHeight);
        float radius = 0.13f + 0.52f * h;
        float edge = smoothstep(0.0f, 0.08f, h) * (1.0f - smoothstep(0.77f, 1.0f, h));
        float3 p{(x + 0.5f) * (2.0f / kWidth) - 1, 2 * h, (z + 0.5f) * (2.0f / kDepth) - 1};
        float2 axis{0.29f * std::sin(7 * h), 0.15f * std::cos(8 * h)};
        float3 q = p * 3.4f + float3(0.7f, -1.2f, 0.3f) + drift;
        float billows = glm::simplex(q) + 0.45f * glm::simplex(2.1f * q) + 0.18f * glm::simplex(4.3f * q);
        float d = length(float2(p.x, p.z) - axis) / radius;
        return edge * (1.0f - smoothstep(0.05f, 1.12f, d - 0.65f * billows));
    }

    struct BakedFrame
    {
        FTexture pixels;
        float maximum;
        TextureHandle texture{};
        size_t layout = 0;
    };

    struct DynamicPair
    {
        size_t firstFrame;
        TextureHandle textures[2]{};
        size_t contents[2]{SIZE_MAX, SIZE_MAX};
    };

    struct BakedClip
    {
        Vector<BakedFrame> frames{GLOBAL_ALLOC};
        Vector<DynamicPair> layouts{GLOBAL_ALLOC};
        // Keep the reference placement for the generated plume.
        float3 domainMin{0}, domainMax{1};
    };

    float MaxDensity(FTexture const& texture)
    {
        auto pixels = texture.GetSubresource();
        auto format = texture.GetFormat();
        if (format == RHIResourceFormat::R8Unorm)
            return float(*std::max_element(pixels.begin(), pixels.end())) / 255.0f;
        CHECK_MSG(format == RHIResourceFormat::R16SignedFloat || format == RHIResourceFormat::R32SignedFloat,
                  "Density DDS must be R8 UNORM, R16 FLOAT or R32 FLOAT");
        float maximum = 0;
        size_t stride = texture.GetBpp() / 8;
        for (size_t i = 0; i < pixels.size(); i += stride)
        {
            float value;
            if (stride == sizeof(float))
                std::memcpy(&value, pixels.data() + i, sizeof(value));
            else
            {
                uint16_t half;
                std::memcpy(&half, pixels.data() + i, sizeof(half));
                value = glm::unpackHalf2x16(half).x;
            }
            CHECK_MSG(std::isfinite(value) && value >= 0, "Volume density must be finite and nonnegative");
            maximum = std::max(maximum, value);
        }
        return maximum;
    }

    void AppendFrame(BakedClip& clip, FTexture&& texture, float maximum)
    {
        auto desc = texture.GetDesc();
        size_t layout = 0;
        for (; layout < clip.layouts.size(); ++layout)
        {
            auto other = clip.frames[clip.layouts[layout].firstFrame].pixels.GetDesc();
            if (desc.extent.x == other.extent.x && desc.extent.y == other.extent.y && desc.extent.z == other.extent.z &&
                desc.format == other.format && desc.mipLevels == other.mipLevels)
                break;
        }
        if (layout == clip.layouts.size())
            clip.layouts.push_back({clip.frames.size()});
        clip.frames.push_back({std::move(texture), maximum, {}, layout});
    }

    void LoadClip(BakedClip& clip, std::filesystem::path const& source)
    {
        namespace fs = std::filesystem;
        Vector<fs::path> paths(GLOBAL_ALLOC);
        if (!source.empty())
        {
            if (fs::is_directory(source))
            {
                for (auto const& entry : fs::directory_iterator(source))
                {
                    auto ext = entry.path().extension().string();
                    if (entry.is_regular_file() && SDL_strcasecmp(ext.c_str(), ".dds") == 0)
                        paths.push_back(entry.path());
                }
                std::sort(paths.begin(), paths.end());
            }
            else if (fs::is_regular_file(source))
                paths.push_back(source);
            CHECK_MSG(!paths.empty(), "No density DDS frames at {}", source.string().c_str());
        }
        size_t count = paths.empty() ? kBakeFrames : paths.size();
        for (size_t frame = 0; frame < count; ++frame)
        {
            FTexture texture(GLOBAL_ALLOC);
            if (!paths.empty())
            {
                LoadDDS(texture, paths[frame].string().c_str());
                CHECK_MSG(texture.IsValid() && texture.GetViewDimension() == RHITextureDimension::E3D,
                          "Expected a 3D density DDS at {}", paths[frame].string().c_str());
            }
            else
            {
                texture.Initialize(RHIResourceFormat::R8Unorm, RHITextureDimension::E3D, kWidth, kHeight, kDepth);
                texture.bytes.resize(texture.GetSize());
                float phase = two_pi<float>() * float(frame) / float(count);
                float3 drift{0.65f * std::sin(phase), 0.65f * (std::cos(phase) - 1), 0.2f * std::sin(2 * phase)};
                int3 lo{kWidth, kHeight, kDepth}, hi{-1};
                auto voxels = texture.GetSubresource();
                for (int z = 0; z < kDepth; ++z)
                    for (int y = 0; y < kHeight; ++y)
                        for (int x = 0; x < kWidth; ++x)
                        {
                            float d = SmokeDensity(x, y, z, drift);
                            voxels[x + kWidth * (y + kHeight * z)] = d > 0.003f ? uint8_t(std::lround(255 * d)) : 0;
                            if (frame == 0 && d > 0.003f)
                            {
                                lo = glm::min(lo, int3(x, y, z));
                                hi = glm::max(hi, int3(x, y, z));
                            }
                        }
                if (frame == 0)
                {
                    float3 activeSize = float3(hi - lo + 1);
                    clip.domainMin = -float3(lo) / activeSize;
                    clip.domainMax = (float3(kWidth, kHeight, kDepth) - float3(lo)) / activeSize;
                }
            }
            float maximum = MaxDensity(texture);
            AppendFrame(clip, std::move(texture), maximum);
        }
    }

    // Prepare descriptors before graph setup. CPU-authored and GPU-authored dynamic volumes
    // both use the ordinary 3D texture pool and the same GSVolume density indices.
    void PrepareTextures(GPUScene& gpu, BakedClip& clip, Source source)
    {
        auto* pool = gpu.GetTexture3DPool();
        if (source != Source::Dynamic && !clip.frames.front().texture.IsValid())
        {
            pool->Reserve(uint32_t(pool->GetStats().activeBindings + clip.frames.size()));
            for (auto& frame : clip.frames)
                CHECK(gpu.Upload(frame.pixels, frame.texture, "Baked density", true) == GPUScene::Result::Ready);
        }
        if (source != Source::Static && !clip.layouts.front().textures[0].IsValid())
        {
            size_t slots = clip.frames.size() > 1 ? 2 : 1;
            pool->Reserve(uint32_t(pool->GetStats().activeBindings + slots * clip.layouts.size()));
            for (auto& layout : clip.layouts)
                for (size_t i = 0; i < slots; ++i)
                    CHECK(gpu.Allocate(clip.frames[layout.firstFrame].pixels.GetDesc(), layout.textures[i], false,
                                       "Mutable density") == GPUScene::Result::Ready);
        }
    }

    Array<uint32_t, 2> UpdateFrames(GPUScene& gpu, BakedClip& clip, size_t index)
    {
        Array<uint32_t, 2> indices;
        bool updating = false;
        for (size_t k = 0; k < indices.size(); ++k)
        {
            size_t frame = (index + k) % clip.frames.size();
            auto& layout = clip.layouts[clip.frames[frame].layout];
            size_t slot = clip.frames.size() > 1 ? (index + k) % 2 : 0;
            indices[k] = layout.textures[slot].index;
            if (layout.contents[slot] == frame)
                continue;
            if (!updating)
                gpu.BeginDynamicUpdate();
            updating = true;
            gpu.UpdateDynamicTextureCPU(layout.textures[slot], clip.frames[frame].pixels);
            layout.contents[slot] = frame;
        }
        if (updating)
            gpu.EndDynamicUpdate();
        return indices;
    }

    GeometryHandle UploadMesh(GPUScene& gpu, FImportedMesh mesh)
    {
        mesh.Optimize();
        mesh.ClusterizeDAG();
        mesh.Quantize();
        GeometryHandle handle{};
        CHECK(gpu.Upload(mesh, handle) == GPUScene::Result::Ready);
        return handle;
    }

    void SubmitScene(GPUScene& gpu, GeometryHandle floor, GeometryHandle box, bool blocker, bool sceneLights,
                     Span<const GSVolume> volumes, uint32_t lamps, float sunOffset = 0, float slit = 0)
    {
        auto tables =
            gpu.BeginScene(blocker ? 2u : 1u, 2u, sceneLights ? 2u + lamps : 1u, false, uint32_t(volumes.size()));
        std::copy(volumes.begin(), volumes.end(), tables.volumes.begin());
        tables.instances[0] = GSInstance{.resourceIndex = floor.index};
        if (blocker)
            tables.instances[1] = GSInstance{.transform = {-2.2f, 1.35f, -0.4f},
                                             .scale = {0.35f, 2.7f, 1.2f},
                                             .materialIndex = 1,
                                             .resourceIndex = box.index};
        if (slit > 0)
            for (int i = 0; i < 2; ++i)
                tables.instances[i] = GSInstance{.transform = {(i ? 1.f : -1.f) * (20.f + slit), 1.85f, 4.f},
                                                 .scale = {40.f, 20.f, .01f}, .resourceIndex = box.index};
        tables.materials[0] = GSMaterial{.baseColorFactor = {0.37f, 0.39f, 0.43f, 1}, .roughnessFactor = 0.9f};
        tables.materials[1] = GSMaterial{.baseColorFactor = {0.18f, 0.22f, 0.29f, 1}, .roughnessFactor = 0.7f};
        tables.lights[0] = GSLight{
            .flags = kGSLightTypeEnvironment, .color = {0.42f, 0.58f, 0.85f}, .power = sceneLights ? 0.25f : 0.0f};
        if (sceneLights)
            tables.lights[1] = GSLight{.flags = kGSLightTypeDirectional | to_integer(GSLightFlagsBits::UseShadow),
                                       .color = {1.0f, 0.84f, 0.65f},
                                       .power = 4.0f,
                                       .direction = normalize(float3(1.0f, -0.65f, 0.3f + sunOffset)),
                                       .params = {0.045f, 0, 0, 0}};
        for (uint32_t i = 0; sceneLights && i < lamps; ++i)
        {
            float angle = two_pi<float>() * i / lamps;
            tables.lights[i + 2] = {.flags = kGSLightTypePoint | to_integer(GSLightFlagsBits::UseShadow),
                                    .color = i % 2 ? float3(.1f, .35f, 1) : float3(1, .3f, .08f),
                                    .power = 32.f / lamps,
                                    .position = {2.f * cos(angle), 2.8f, 2.f * sin(angle)}};
        }
        gpu.EndScene(tables);
    }

    bool QualitySlider(ExampleInputState& input, StringView label, uint32_t& value, uint32_t minimum, uint32_t maximum)
    {
        float v = float(value);
        if (!Examples_Slider(input, label, v, float(minimum), float(maximum), 1.0f, "", true, 0))
            return false;
        value = uint32_t(v);
        return true;
    }

    void PreviewControls(ExampleInputState& input, bool hud, ExampleRenderer mode, RendererConfig& cfg,
                         RendererUBO& ubo, VolumeExample::Cornell& room, RHIDevice const& device)
    {
        auto& grid = cfg.froxel;
        if ((hud && Examples_Button(input, grid.enabled ? "[M] Froxel fog" : "[M] Ray march")) ||
            input.KeyPressed(SDLK_M))
        {
            grid.enabled = !grid.enabled;
            grid.display = cfg.oitView = 0;
            if (!grid.enabled)
                room.alphaMode = GSAlphaMode::Stochastic;
            input.wantResizeOrRebuild = true;
        }
        if (grid.enabled)
        {
            if (hud && IsRealtimePT(mode) && !grid.slab)
            {
                if (Examples_Button(input, kFroxelLighting[grid.lighting]))
                {
                    grid.lighting = (grid.lighting + 1) % std::size(kFroxelLighting);
                    input.wantResizeOrRebuild = true;
                }
                if (Examples_Button(input, cfg.ptSharc ? "SHaRC on" : "SHaRC off"))
                {
                    cfg.ptSharc = !cfg.ptSharc;
                    input.wantResizeOrRebuild = true;
                }
                Examples_SameLine(input);
                if (Examples_Button(input, cfg.ptDenoise ? "Denoise on" : "Denoise off"))
                {
                    cfg.ptDenoise = !cfg.ptDenoise;
                    input.wantResizeOrRebuild = true;
                }
            }
            if (IsRaster(mode) && room.HasField() && !grid.slab &&
                ((hud &&
                  Examples_Button(input, grid.probeLighting ? "[P] APV surfaces + fog" : "[P] APV surfaces only")) ||
                 input.KeyPressed(SDLK_P)))
            {
                grid.probeLighting = !grid.probeLighting;
                input.wantResizeOrRebuild = true;
            }
            if (!FroxelViewAvailable(grid, IsRealtimePT(mode), grid.display))
                grid.display = 0;
            if ((hud && Examples_Button(input, Format("[V] View   {}", kFroxelViews[grid.display]))) ||
                input.KeyPressed(SDLK_V))
            {
                do
                    grid.display = (grid.display + 1) % std::size(kFroxelViews);
                while (!FroxelViewAvailable(grid, IsRealtimePT(mode), grid.display));
                cfg.oitView = 0;
                input.wantResizeOrRebuild = true;
            }
            if (!grid.slab && input.KeyPressed(SDLK_I))
            {
                grid.display = grid.display == 11 ? 0 : 11;
                cfg.oitView = 0;
                input.wantResizeOrRebuild = true;
            }
            if (hud)
            {
                if (!grid.slab)
                    Examples_Text(input, "[I] Indirect / composite");
                input.wantResizeOrRebuild |= QualitySlider(input, "Tile px", grid.tileSize, 4, 128);
                auto previousSlices = grid.slices;
                if (QualitySlider(input, "Slices", grid.slices, 1, std::min(1024u, device.GetCapabilities().maxImageDimension3D)))
                {
                    grid.slice = std::min(grid.slice * grid.slices / previousSlices, grid.slices - 1);
                    input.wantResizeOrRebuild = true;
                }
                input.wantResizeOrRebuild |=
                    Examples_Slider(input, "Range", grid.range, .01f, std::max(64.f, grid.range), .25f, "m", true, 2);
                input.wantResizeOrRebuild |= Examples_Slider(input, "Z scale", grid.depthDistributionScale,
                                                            1, std::max(128.f, grid.depthDistributionScale), 1, "", true, 1);
                if (!grid.slab && Examples_Button(input, grid.depthCull ? "Fog depth cull on" : "Fog depth cull off"))
                {
                    grid.depthCull = !grid.depthCull;
                    input.wantResizeOrRebuild = true;
                }
                grid.startDistance = std::min(grid.startDistance, FroxelSettings::MaxStart(grid.range));
                if (grid.range > .01f)
                    input.wantResizeOrRebuild |= Examples_Slider(input, "Fog start", grid.startDistance, 0,
                        FroxelSettings::MaxStart(grid.range), .05f, "m", true, 2);
                if (!grid.slab && Examples_Button(input, grid.temporal ? "Fog history on" : "Fog history off"))
                {
                    grid.temporal = !grid.temporal;
                    input.wantResizeOrRebuild = true;
                }
                if (Examples_Button(input, grid.cubic ? "Cubic resolve" : "Linear resolve"))
                {
                    grid.cubic = !grid.cubic;
                    input.wantResizeOrRebuild = true;
                }
                if (cfg.renderExtent.x && cfg.renderExtent.y)
                {
                    auto [shape, tile, bytes] = Froxel::FogLayout(device, cfg.renderExtent, grid, IsRealtimePT(mode));
                    Examples_Text(input, Format("{}x{}x{}   {}px   {:.1f} MiB", shape.width, shape.height, shape.slices,
                                                tile, double(bytes) / (1u << 20)));
                }
                if (grid.display && grid.slices > 1)
                    input.wantResizeOrRebuild |= QualitySlider(input, "Slice", grid.slice, 0, grid.slices - 1);
            }
        }
        else if (hud)
        {
            input.wantResizeOrRebuild |= QualitySlider(input, "Scale %", cfg.fogRenderScalePercent, 1, 100);
            QualitySlider(input, "View steps", ubo.fogViewSteps, 1, 256);
        }
        if (hud)
            QualitySlider(input, "Shadow steps", ubo.fogShadowSteps, 1, 64);
    }

    struct GridReadback
    {
        ResourceHandle cells{}, integral{}, depth{};
        FroxelGrid grid{};
        uint32_t historyFields{};

        void Read(Renderer* r, RendererOutputs const& out, FroxelSettings const& settings, bool readDepth)
        {
            grid = out.fogGrid;
            bool realtime = out.kind == RendererKind::Realtime;
            historyFields = settings.FieldCount(realtime) - 2;
            auto layout = Froxel::FogLayout(*r->GetDevice(), out.extent, settings, realtime);
            Println("Froxel tile {}px, Z scale {:.2f}, {} fields, {:.2f} MiB before aliasing", layout.tileSize,
                    grid.depthScale, settings.FieldCount(realtime), double(layout.bytes) / (1u << 20));
            CHECK(grid.width && grid.height && grid.slices);
            auto copy = [=](ResourceHandle image, RHIExtent3D extent, RHITextureAspectFlagBits aspect)
            {
                auto buffer =
                    r->CreateResource("Grid readback",
                                      RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Readback,
                                                                 .hostAccess = RHIResourceHostAccess::ReadWrite,
                                                                 .coherent = true},
                                                    .usage = RHIBufferUsageBits::TransferDestination,
                                                    .size = size_t(extent.x) * extent.y * extent.z *
                                                        (aspect == RHITextureAspectFlagBits::Depth ? 4 : 8)});
                r->CreatePass(
                    "Read grid", RHIDeviceQueueType::Graphics, 0,
                    [=](PassHandle p, Renderer* g)
                    {
                        g->MakePassUncullable(p);
                        g->BindTextureCopySrc(p, image, RHITextureSubresourceRange::Create(aspect));
                        g->BindBufferCopyDst(p, buffer);
                    },
                    [=](PassHandle, Renderer* g, RHICommandList* cmd)
                    {
                        cmd->CopyImageToBuffer(
                            g->DerefResource(image).Get<RHITexture*>(), RHITextureLayout::TransferSrc,
                            g->DerefResource(buffer).Get<RHIBuffer*>(),
                            {{{.srcLayer = {.aspect = aspect, .layerCount = 1}, .extent = extent}}});
                    });
                return buffer;
            };
            const RHIExtent3D extent{grid.width, grid.height, grid.slices};
            cells = copy(out.fogCells, extent, RHITextureAspectFlagBits::Color);
            integral = copy(out.fogIntegral, extent, RHITextureAspectFlagBits::Color);
            if (readDepth)
                depth = copy(out.depth, {out.extent.x, out.extent.y, 1}, RHITextureAspectFlagBits::Depth);
        }

        void CheckDepth(Renderer* r, RendererUBO const& view, bool ortho) const
        {
            auto* z = r->DerefResource(depth).Get<RHIBuffer*>()->Map<float>();
            auto* source = r->DerefResource(cells).Get<RHIBuffer*>()->Map<uint16_t>();
            uint32_t plane = grid.width * grid.height;
            Vector<uint32_t> required(plane, 0u, GLOBAL_ALLOC);
            uint32_t sky = 0, skipped = 0;
            auto const& p = view.proj;
            for (uint32_t y = 0; y < view.fbHeight; ++y)
                for (uint32_t x = 0; x < view.fbWidth; ++x)
                {
                    double deviceZ = z[y * uint32_t(view.fbWidth) + x];
                    sky += deviceZ == 0;
                    double d = deviceZ == 0 ? grid.range + view.zNear :
                        (p[3][2] - deviceZ * p[3][3]) / (p[2][2] - deviceZ * p[2][3]);
                    double offset = std::max(0., d - grid.startDistance - (ortho ? view.zNear : 0));
                    double layer = ortho ? grid.slices * offset / (grid.range - grid.startDistance) :
                        grid.depthScale * std::log2(1 + offset * grid.depthFactor);
                    auto count = uint32_t(std::ceil(std::min(layer, double(grid.slices))));
                    double u = ((x + .5) / view.fbWidth - .5 * view.rasterJitterNDC.x) * grid.width - .5;
                    double v = ((y + .5) / view.fbHeight + .5 * view.rasterJitterNDC.y) * grid.height - .5;
                    int radius = grid.cubic ? 2 : 1;
                    for (int j = int(std::floor(v)) + 1 - radius; j <= int(std::floor(v)) + radius; ++j)
                        for (int i = int(std::floor(u)) + 1 - radius; i <= int(std::floor(u)) + radius; ++i)
                        {
                            if (std::abs(i - u) >= radius || std::abs(j - v) >= radius) continue;
                            auto& n = required[std::clamp(j, 0, int(grid.height) - 1) * grid.width +
                                               std::clamp(i, 0, int(grid.width) - 1)];
                            n = std::max(n, count);
                        }
                }
            for (uint32_t i = 0; i < plane * grid.slices; ++i)
                if (source[4 * i + 3] == 0)
                {
                    ++skipped;
                    CHECK_MSG(i / plane >= required[i % plane], "Visible fog culled: column {} slice {}", i % plane, i / plane);
                }
            CHECK(sky && sky < view.fbWidth * view.fbHeight && skipped > 0);
            Println("Froxel depth: {} sky pixels, {} culled cells, all visible taps retained.", sky, skipped);
        }

        Array<glm::dvec3, 2> Check(Renderer* r, uint32_t display) const
        {
            auto* source = r->DerefResource(cells).Get<RHIBuffer*>()->Map<uint16_t>();
            auto* prefix = r->DerefResource(integral).Get<RHIBuffer*>()->Map<uint16_t>();
            uint32_t plane = grid.width * grid.height, count = plane * grid.slices;
            uint32_t active = 0, invalid = 0, fallback = 0, cached = 0, sky = 0;
            Array<glm::dvec3, 2> halves{glm::dvec3(0), glm::dvec3(0)};
            for (uint32_t i = 0; i < count; ++i)
            {
                auto j = 4 * i;
                float tr = glm::unpackHalf1x16(prefix[j + 3]);
                float sigma = glm::unpackHalf1x16(source[j + 3]);
                float last = i < plane ? 1.f : glm::unpackHalf1x16(prefix[j + 3 - 4 * plane]);
                bool valid = sigma >= 0 && tr >= 0 && tr <= last;
                for (uint32_t c = 0; c < 4; ++c)
                    valid &= std::isfinite(glm::unpackHalf1x16(source[j + c])) &&
                        std::isfinite(glm::unpackHalf1x16(prefix[j + c]));
                invalid += !valid;
                active += sigma > 0;
                if (sigma > 0)
                    for (uint32_t c = 0; c < 3; ++c)
                        halves[i % grid.width >= grid.width / 2][c] += glm::unpackHalf1x16(source[j + c]);
                if (display == 12)
                {
                    fallback += glm::unpackHalf1x16(source[j]) > 0;
                    cached += glm::unpackHalf1x16(source[j + 1]) > 0;
                    sky += glm::unpackHalf1x16(source[j + 2]) > 0;
                }
            }
            Println("Froxel metrics {}x{}x{} active {} / {}, field bytes {}, invalid {}", grid.width, grid.height,
                    grid.slices, active, count, count * 16u, invalid);
            auto sum = halves[0] + halves[1];
            Println("Froxel metrics source sum RGB {:.5f} {:.5f} {:.5f}", sum.x, sum.y, sum.z);
            if (historyFields)
                Println("Froxel metrics additional history bytes {}", count * 8u * historyFields);
            if (display == 12)
                Println("Froxel metrics gather fallback {}, SHaRC {}, sky {}", fallback, cached, sky);
            CHECK(invalid == 0);
            return halves;
        }
    };

    void CheckFogCulling(RendererUBO view, GPUScene const& scene)
    {
        // Put the first volume into a known unit box in view space, then move
        // it relative to the camera without changing the committed scene.
        auto box = glm::inverse(scene.GetVolume(0).TextureToWorld());
        auto visible = [&](float3 origin, float range, float start = 0)
        {
            view.view = glm::translate(glm::mat4(1), origin) * box;
            CullFogVolumes(view, scene, range, start);
            return (view.fogViewMask[0] & 1u) != 0;
        };
        CHECK(visible({-.5f, -.5f, -2}, 12));
        CHECK(!visible({-.5f, -.5f, -2}, 12, 3));
        CHECK(visible({-.5f, -.5f, -2}, 12, 1.5f));
        CHECK(!visible({100, 0, -2}, 12));
        CHECK(!visible({0, 0, 2}, 12));
        CHECK(!visible({0, 0, -15}, 12));
        CHECK(visible({-.5f, -.5f, -15}, 0));
        CHECK(visible({-.5f, -.5f, -.5f}, 12));
    }

    // Independent Beer-Lambert integrals with explicit 2x2 or 4x4 XY weights.
    void CheckSlabs(const uint16_t* rgba, RHIExtent2D size, FroxelGrid grid, RendererUBO const& camera, bool ortho)
    {
        double start = grid.startDistance, range = grid.range;
        double denom = std::exp2(double(grid.slices) / grid.depthScale) - 1;
        auto edge = [&](int i)
        {
            double t = ortho ? double(i) / grid.slices : (std::exp2(i / double(grid.depthScale)) - 1) / denom;
            return std::lerp(start, range, t);
        };
        auto lengthThrough = [&](double z)
        {
            return std::max(0., std::min(z, edge(grid.slices / 2)) - edge(grid.slices / 4)) +
                std::max(0., z - edge(3 * grid.slices / 4));
        };
        auto scale = [&](double u, double v)
        {
            auto x = (2 * u - 1) / camera.proj[0][0], y = (2 * v - 1) / camera.proj[1][1];
            return ortho ? 1. : std::sqrt(1 + x * x + y * y);
        };
        auto weight = [&](double d)
        {
            d = std::abs(d);
            if (!grid.cubic) return 1 - d;
            return d < 1 ? 2. / 3 - d*d + .5*d*d*d : (2-d)*(2-d)*(2-d) / 6;
        };
        double worst = 0;
        for (uint32_t y = 0; y < size.y; ++y)
            for (uint32_t x = 0; x < size.x; ++x)
            {
                double u = (x + .5) / size.x - .5 * camera.rasterJitterNDC.x;
                double v = (y + .5) / size.y + .5 * camera.rasterJitterNDC.y;
                double q = double(x) / (size.x - 1) * grid.slices;
                int i = std::min(int(q), int(grid.slices) - 1);
                double prior = lengthThrough(edge(i)), next = lengthThrough(edge(i + 1));
                double z = std::lerp(edge(i), edge(i + 1), q - i);
                double t = ortho ? q - i : grid.depthScale * std::log2(1 + (z - start) / (range - start) * denom) - i;
                double a = u * grid.width - .5, b = v * grid.height - .5;
                double tr = 0;
                int extra = grid.cubic ? 1 : 0;
                for (int dy = -extra; dy < 2 + extra; ++dy)
                    for (int dx = -extra; dx < 2 + extra; ++dx)
                    {
                        double xx = std::floor(a) + dx, yy = std::floor(b) + dy;
                        double sx = std::clamp(xx, 0., double(grid.width - 1));
                        double sy = std::clamp(yy, 0., double(grid.height - 1));
                        double k = -.25 * scale((sx + .5) / grid.width, (sy + .5) / grid.height);
                        tr += weight(xx - a) * weight(yy - b) * std::lerp(std::exp(k * prior), std::exp(k * next), t);
                    }
                double ref[] = {.25 * (1 - tr), .5 * (1 - tr), 1 - tr, tr};
                for (int c = 0; c < 4; ++c)
                {
                    float value = glm::unpackHalf1x16(rgba[(y * size.x + x) * 4 + c]);
                    CHECK(std::isfinite(value));
                    worst = std::max(worst, std::abs(value - ref[c]));
                }
            }
        Println("Froxel {} maximum error {}", ortho ? "orthographic" : "perspective", worst);
        CHECK(worst < .002);
    }
} // namespace

int main(int argc, char** argv)
{
    using namespace VolumeExample;
    argh::parser args(argc, argv, argh::parser::PREFER_PARAM_FOR_UNREG_OPTION);
    auto capture = args.params().find("capture");
    bool test = args["test-froxel"];
    const bool testHistory = args["test-froxel-history"];
    const bool testThin = args["test-froxel-thin"];
    const bool testDepth = args["test-froxel-depth"];
    const bool testCornell = args["test-cornell"];
    bool offscreen = test || testHistory || testThin || testDepth || testCornell || capture != args.params().end();
    BakedClip clip;
    std::filesystem::path ddsSource;
    if (auto file = args.params().find("density-dds"); file != args.params().end())
        ddsSource = file->second.c_str();
    auto nvdb = args.params().find("nvdb");
    bool importedGrid = nvdb != args.params().end();
    float3 importedSize{1};
    const bool uniform = args["uniform"] || testHistory || testThin || testDepth;
    String sceneName, preset, transparency;
    args("scene", (test || importedGrid || !ddsSource.empty() || uniform || args["slab"]) ? "plumes" : "cornell") >>
        sceneName;
    bool const cornell = sceneName == "cornell";
    CHECK(cornell || sceneName == "plumes");
    Cornell room;
    args("preset", testCornell ? "bounce" : "mixed") >> preset;
    uint32_t presetIndex = 0;
    while (presetIndex < std::size(kPresetArgs) && preset != kPresetArgs[presetIndex])
        ++presetIndex;
    CHECK(presetIndex < std::size(kPresetArgs));
    room.preset = Preset(presetIndex);
    room.bake = !args["no-apv"];
    auto bakeQuality = args.params().find("apv-quality");
    if (bakeQuality != args.params().end())
    {
        if (!cornell || (bakeQuality->second != "high" && bakeQuality->second != "fast"))
        {
            std::fprintf(stderr, "--apv-quality requires the Cornell scene and either high or fast\n");
            return 1;
        }
        room.quality = bakeQuality->second == "fast" ? kFastBake : kHighBake;
    }
    if (auto file = args.params().find("apv-load"); file != args.params().end())
        room.load = file->second.c_str();
    if (auto file = args.params().find("apv-save"); file != args.params().end())
        room.save = file->second.c_str();
    args("transparency", "none") >> transparency;
    CHECK(cornell || (transparency == "none" && preset == "mixed" && room.load.empty() && room.save.empty()));
    if (uniform)
    {
        CHECK(!importedGrid && ddsSource.empty());
        FTexture density(GLOBAL_ALLOC);
        density.Initialize(RHIResourceFormat::R8Unorm, RHITextureDimension::E3D, 2, 2, 2);
        density.bytes.resize(density.GetSize());
        std::memset(density.bytes.data(), 255, density.bytes.size());
        AppendFrame(clip, std::move(density), 1.f);
    }
    else if (importedGrid)
    {
        if (!ddsSource.empty())
        {
            std::fprintf(stderr, "Specify one of --nvdb or --density-dds\n");
            return 1;
        }
        int resolution = 256;
        if (!(args("bake-res", 256) >> resolution) || resolution < 0)
        {
            std::fprintf(stderr, "--bake-res requires a nonnegative resolution (0 uses native spacing)\n");
            return 1;
        }
        auto grid = args.params().find("grid");
        String error;
        if (!BakeVolumeDensity(
                nvdb->second, grid == args.params().end() ? nullptr : grid->second.c_str(), uint32_t(resolution),
                [&](auto const&, FTexture&& tex, float maximum, float3 lo, float3 hi)
                {
                    importedSize = hi - lo;
                    AppendFrame(clip, std::move(tex), maximum);
                },
                error))
        {
            std::fprintf(stderr, "Volume import failed: %s\n", error.c_str());
            return 1;
        }
    }
    else
        LoadClip(clip, ddsSource);
    SDL_Window* window = offscreen
        ? nullptr
        : SDL_CreateWindow(FOUNDATION_APPLICATION_TITLE("Volume Scattering"), cornell ? 1536 : 1280,
                           cornell ? 768 : 800, Examples_SDLWindowFlagsVulkan);
    CHECK(offscreen || window);
    bool profile = offscreen && args["profile"];
    auto ctx = Examples_InitVulkan(window, argc, argv, {.profilePasses = profile});
    Vector<Renderer::DebugGraphNode> nodes(GLOBAL_ALLOC);
    Vector<Renderer::DebugGraphEdge> edges(GLOBAL_ALLOC);
    Vector<double> times(GLOBAL_ALLOC);
    GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, GPUSceneDesc{});
    auto floor = UploadMesh(gpu, Examples_MakePlaneMesh(cornell ? 1 : 24));
    auto box = UploadMesh(gpu, Examples_MakeBoxMesh(1));
    room.box = box;
    room.pane = floor;
    gpu.Join();
    Source source = Source::Static;
    if (auto s = args.params().find("source"); s != args.params().end())
    {
        if (s->second == "dynamic")
            source = Source::Dynamic;
        else if (s->second == "mixed")
            source = Source::Mixed;
        else
            CHECK(s->second == "texture" || s->second == "static");
    }
    float clipFrame = 0;
    CHECK(args("frame", 0.0f) >> clipFrame);
    CHECK(std::isfinite(clipFrame) && clipFrame >= 0);
    float clipFPS = 4.0f;
    CHECK(args("fps", clipFPS) >> clipFPS);
    CHECK(std::isfinite(clipFPS) && clipFPS > 0);
    bool playing = !offscreen && (!cornell || args["play"]) && !args.params().contains("frame");
    bool blocker = (cornell || !importedGrid) && !args["no-blocker"];
    bool sceneLights = !args["no-lights"];
    float emission = 0, albedoScale = 1;
    CHECK(args("emission", room.preset == Preset::Glow ? 2.5f : 0.f) >> emission);
    CHECK(std::isfinite(emission) && emission >= 0);
    const float maxEmission = std::max(8.0f, emission);
    CHECK(args("albedo", 1.0f) >> albedoScale);
    CHECK(albedoScale >= 0 && albedoScale <= 1);
    GSVolume volumes[] = {
        {{-1.7f, 0.05f, -1.25f}, 2.0f, {0.9f, 4.4f, 1.1f}, 1, {0.96f, 0.97f, 0.99f}, 0.35f},
        {{1.0f, 0.05f, -0.85f}, 2.0f, {2.5f, 2.4f, 0.55f}, 1, {0.80f, 0.90f, 0.98f}, 0.35f},
    };
    if (cornell)
    {
        volumes[0].boundsMin = {-2.12f, .012f, .02f};
        volumes[0].boundsMax = {.25f, 4.35f, 2.29f};
        volumes[1].boundsMin = {.37f, 1.47f, .26f};
        volumes[1].boundsMax = {1.95f, 3.95f, 1.78f};
        volumes[0].anisotropy = .12f;
        volumes[0].albedo = volumes[1].albedo = float3(.95f);
    }
    else if (importedGrid)
    {
        float3 size = importedSize * (4.2f / std::max({importedSize.x, importedSize.y, importedSize.z}));
        volumes[0].boundsMin = {-0.5f * size.x, 0.05f, -0.5f * size.z};
        volumes[0].boundsMax = volumes[0].boundsMin + size;
    }
    if (uniform)
    {
        volumes[0].boundsMin = cornell ? float3(-2.8f, 0, -2.8f) : float3(-64);
        volumes[0].boundsMax = cornell ? float3(2.8f, 5.6f, 2.8f) : float3(64);
    }
    auto const placements = std::to_array(volumes);
    auto submitted = placements;
    bool previousBlocker = blocker;
    bool frameSubmitted = true;
    RendererUBO ubo{};
    auto quality = [&](const char* option, uint32_t initial, uint32_t minimum, uint32_t maximum)
    {
        int value = int(initial);
        CHECK(args(option, value) >> value);
        CHECK_MSG(value >= int(minimum) && value <= int(maximum), "{} must be in [{}, {}]", option, minimum, maximum);
        return uint32_t(value);
    };
    uint32_t samplesPerFrame = quality("spp", 1, 1, 16);
    uint32_t lamps = quality("lamps", 0, 0, 1024);
    room.lamps = lamps;
    room.quality.samples = quality("apv-samples", room.quality.samples, 1, 65536);
    ubo.ptMaxBounces = quality("bounces", 5, 0, 32);
    ubo.ptFogShadowSamples = quality("fog-shadow-samples", ubo.ptFogShadowSamples, 1, 16);
    ubo.fogViewSteps = quality("view-steps", ubo.fogViewSteps, 1, 256);
    ubo.fogShadowSteps = quality("shadow-steps", ubo.fogShadowSteps, 1, 64);
    RendererConfig cfg{};
    if (args["no-occlusion"]) cfg.cullFlags &= ~CullFlagsBits::Occlusion;
    room.panes = transparency != "none";
    room.alphaMode = room.panes && transparency != "stochastic" ? GSAlphaMode::Blended : GSAlphaMode::Stochastic;
    if (transparency == "forward")
        cfg.transparency = RasterTransparency::ForwardReference;
    else if (transparency == "avboit")
        cfg.transparency = RasterTransparency::AVBOIT;
    else
        CHECK(!room.panes || transparency == "stochastic");
    cfg.oitAdaptive = !args["fixed"];
    cfg.oitGridShading = args["oit-grid-shading"];
    cfg.oitRange = 16;
    cfg.oitSlices = quality("oit-slices", 128, 1, 256);
    cfg.oitTileSize = quality("oit-tile", 8, 4, 128);
    cfg.oitView = quality("oit-view", 0, 0, 4);
    auto& grid = cfg.froxel;
    grid.probeLighting = !args["no-fog-apv"];
    grid.lighting = quality("fog-lighting", 0, 0, 3);
    const bool rasterFogLights = args.params().contains("raster-fog-lights");
    grid.rasterLights = RasterFogLights(quality("raster-fog-lights", uint32_t(grid.rasterLights), 0,
                                               uint32_t(RasterFogLights::SunOnly)));
    grid.depthCull = !args["no-fog-cull"] && !testHistory;
    grid.budgetMiB = quality("fog-budget", grid.budgetMiB, 16, 2048);
    CHECK(args("depth-scale", 32.f) >> grid.depthDistributionScale);
    CHECK(grid.depthDistributionScale >= 1 && grid.depthDistributionScale <= 1024);
    grid.cubic = !args["linear-fog"];
    grid.temporal = !args["no-fog-temporal"];
    grid.historyMissSamples = quality("fog-miss-samples", grid.historyMissSamples, 1, 4);
    CHECK(args("fog-history-weight", .9f) >> grid.historyWeight);
    CHECK(grid.historyWeight >= 0 && grid.historyWeight <= .98f);
    bool metrics = test || testHistory || testThin || testDepth || testCornell || (offscreen && args["metrics"]);
    GridReadback fields;
    bool fusedFog = false;
    grid.enabled =
        args["froxel"] || args["slab"] || grid.lighting != 0 || rasterFogLights ||
        metrics || args.params().contains("grid-view");
    cfg.ptSharc = !args["no-sharc"];
    cfg.ptDenoise = !args["no-denoise"];
    grid.tileSize = quality("tile", cornell ? 6 : testDepth ? 8 : 16, 4, 128);
    grid.slices = quality("slices", cornell ? 144 : 64, 1, ctx.device->GetCapabilities().maxImageDimension3D);
    grid.display = quality("grid-view", 0, 0, uint32_t(std::size(kFroxelViews)) - 1);
    grid.slab = args["slab"] || test;
    CHECK(args("range", cornell ? 16.f : 48.f) >> grid.range);
    if (test || testHistory || testDepth) grid.range = 12;
    CHECK(std::isfinite(grid.range) && grid.range >= .01f && grid.range <= 1e5f);
    CHECK(args("fog-start", testHistory ? 1.f : 0.f) >> grid.startDistance);
    CHECK(grid.startDistance >= 0 && grid.startDistance <= FroxelSettings::MaxStart(grid.range));
    float scale = std::max(grid.depthDistributionScale, FroxelSettings::MinDepthScale(grid.slices));
    float t = std::clamp(((cornell ? 9.32f : 8.8f) - grid.startDistance) / (grid.range - grid.startDistance), 0.f, 1.f);
    uint32_t plumeSlice = std::min(grid.slices - 1, uint32_t(scale * std::log2(1 + t * (std::exp2(grid.slices / scale) - 1))));
    grid.slice = quality("slice", plumeSlice, 0, grid.slices - 1);
    RHIExtent2D captureSize{quality("width", testDepth ? 321 : 720, 16, 8192),
                            quality("height", testDepth ? 181 : 480, 16, 8192)};
    bool ortho = false;
    if (test)
    {
        FroxelSettings sizing{.tileSize = 8, .slices = 128, .lighting = 1};
        auto ambient = Froxel::FogLayout(*ctx.device.Get(), {2547, 1321}, sizing, true);
        if (ctx.device->GetCapabilities().maxImageDimension3D >= 319)
        {
            CHECK(ambient.grid.width == 319 && ambient.grid.height == 166);
        }
        CHECK(sizing.FieldCount(true) == 3);
        sizing.lighting = 2;
        CHECK(sizing.FieldCount(true) == 6 && sizing.FieldCount(false) == 3);
        sizing.budgetMiB = 32;
        auto budget = Froxel::FogLayout(*ctx.device.Get(), {2547, 1321}, sizing, true);
        CHECK(budget.tileSize > ambient.tileSize && budget.bytes <= (32u << 20));
        sizing.temporal = false;
        CHECK(sizing.FieldCount(true) == 2);
        grid.display = ~0u;
        cfg.temporalReconstruction = true; // FP16 AOVs for readback
        captureSize = {4 * std::clamp(grid.slices, 4u, 1023u) + 1, 97};
    }
    if (testHistory)
    {
        CHECK(!cornell && !grid.slab && sceneLights && !testCornell);
        grid.display = 13;
        captureSize = {321, 181};
    }
    if (testDepth)
    {
        CHECK(!cornell && grid.UseDepthCull() && blocker && !testCornell);
        grid.display = 13;
    }
    cfg.fogRenderScalePercent = quality("fog-scale", cfg.fogRenderScalePercent, 1, 100);
    if (args["uniform-lights"])
        cfg.rasterLightSampler = cfg.lightSamplerMode = LightSampler::Uniform;
    cfg.ptShaderExecutionReordering = !args["no-ser"];
    bool const hasRT = ctx.device->GetCapabilities().raytracingInline;
    const bool rasterOptions = rasterFogLights || room.panes || !room.load.empty() || !room.save.empty() || !room.bake ||
        !grid.probeLighting || bakeQuality != args.params().end() || args.params().contains("apv-samples") ||
        testCornell;
    ExampleRenderer mode = !hasRT || rasterOptions ? ExampleRenderer::Raster
        : grid.enabled || cornell || args["march"] ? ExampleRenderer::RealtimePT
                                                   : ExampleRenderer::ProgressivePT;
    if (auto m = args.params().find("mode"); m != args.params().end())
    {
        if (m->second == "raster")
            mode = ExampleRenderer::Raster;
        else if (m->second == "realtime")
            mode = ExampleRenderer::RealtimePT;
        else
        {
            CHECK(m->second == "progressive");
            mode = ExampleRenderer::ProgressivePT;
        }
    }
    if (test)
        mode = ExampleRenderer::Raster;
    CHECK(!args["march"] ||
          (!grid.enabled && !IsProgressivePT(mode) && room.alphaMode == GSAlphaMode::Stochastic));
    CHECK((room.load.empty() && room.save.empty()) ||
          (room.bake && IsRaster(mode) && sceneLights && room.preset != Preset::Glow));
    CHECK(!grid.enabled || !IsProgressivePT(mode));
    CHECK(!grid.lighting || IsRealtimePT(mode));
    CHECK(!rasterFogLights || IsRaster(mode));
    CHECK(hasRT || IsRaster(mode));
    if (testCornell)
    {
        CHECK(cornell && room.preset == Preset::Bounce && IsRaster(mode) && !room.panes && room.bake && sceneLights &&
              !grid.slab);
        grid.display = 10;
        grid.probeLighting = true;
    }
    // Retain both preview settings across interactive renderer switches.
    // ProgressivePT ignores the grid and only RealtimePT uses the sampled lighting modes.
    if (cornell && !args["march"])
        grid.enabled = true;
    if (cornell && !args.params().contains("fog-lighting"))
        grid.lighting = 2;
    CHECK(test || FroxelViewAvailable(grid, IsRealtimePT(mode), grid.display));
    volumes[0].selfShadowing = args["self-shadowing"];
    args("density", uniform ? .05f : importedGrid ? 9.0f : 2.0f) >> volumes[0].densityScale;
    CHECK(volumes[0].densityScale >= 0 && std::isfinite(volumes[0].densityScale));
    uint32_t captureSamples = 64;
    args("samples", 64u) >> captureSamples;
    captureSamples = std::max(1u, captureSamples);
    if (testThin)
    {
        CHECK(!test && !testDepth && !testHistory && !testCornell && !cornell);
        // A stationary, emissive medium. The first slice lies wholly inside the box.
        // Rounding sigma to the first FP16 subnormal used to amplify history every frame.
        grid = FroxelSettings{.slices = 16, .range = 800, .depthCull = false, .lighting = grid.lighting};
        captureSize = {160, 96};
        captureSamples = 160;
        sceneLights = false;
        volumes[0].densityScale = 7.7e-8f;
        emission = 50.f;
    }
    ResourceHandle readback = kInvalidHandle;
    // Keep SSR and SSGI out of the volume comparison. RT shadows are independent.
    cfg.viewFlags = hasRT && !test && !args["no-ray-shadows"] ? ViewFlagsBits::EnableRasterRTShadows : ViewFlagsBits{};
    if (cornell)
    {
        // Resolve the small room's punctual lights per pixel so direct lighting needs no RELAX.
        cfg.rasterLocalLightSamples = 0;
        cfg.rasterShadowScalePercent = 100;
        cfg.rasterDenoiser = RasterDenoiser::Raw;
    }
    FExampleOrbitCamera camera{.center = {0, 1.85f, 0},
                               .radius = 8.8f,
                               .rot = angleAxis(radians(-10.0f), float3(1, 0, 0)),
                               .fovY = radians(40.0f)};
    if (cornell)
        camera = {.center = {0, 2.78f, 0}, .radius = 10.4f, .rot = quat(0, 0, 0, 1), .fovY = radians(42.f)};
    if (testDepth) camera.rot = angleAxis(0.f, float3(1, 0, 0));
    const auto home = camera;
    bool hud = !offscreen;
    TAAConfig taa{.historyWeight = .99f, .neighborhoodClamp = false};
    ExampleInputState input;
    uint64_t previousTick = SDL_GetTicksNS();
    while (true)
    {
        Examples_BeginFrameInput(input);
        if (Examples_PollEvents(window, ctx, input))
            break;
        uint64_t now = SDL_GetTicksNS();
        float dt = float(now - previousTick) * 1e-9f;
        bool reset = camera.Update(input, dt);
        previousTick = now;
        if (input.KeyPressed(SDLK_H))
            hud = !hud;
        if (input.KeyPressed(SDLK_R))
        {
            camera = home;
            reset = true;
        }
        if (clip.frames.size() > 1 && frameSubmitted)
        {
            if (input.KeyPressed(SDLK_SPACE))
                playing = !playing;
            if (playing)
            {
                clipFrame = float(std::fmod(clipFrame + double(dt) * clipFPS, double(clip.frames.size())));
                reset = true;
            }
        }
        auto header = [&](StringView label)
        {
            Examples_PushColor(input, 104, 244, 203);
            Examples_Text(input, label);
            Examples_PopColor(input);
        };
        Examples_PushScale(input, 1);
        if (hud)
        {
            header(cornell ? "CORNELL BOX    /    VOLUME SCATTERING" : "VOLUME SCATTERING");
            if (hasRT && Examples_RendererSwitchButton(input, mode))
            {
                grid.display = cfg.oitView = 0;
                input.wantResizeOrRebuild = true;
            }
        }
        if (cornell)
        {
            auto selection = uint32_t(room.preset);
            if (hud && Examples_Button(input, Format("[1-4]   {}", kPresets[selection])))
                selection = (selection + 1) % std::size(kPresets);
            for (uint32_t i = 0; i < std::size(kPresets); ++i)
                if (input.KeyPressed(SDLK_1 + i))
                    selection = i;
            if (room.preset != Preset(selection))
            {
                room.preset = Preset(selection);
                emission = room.preset == Preset::Glow ? 2.5f : 0.f;
                sceneLights = true;
                input.wantResizeOrRebuild = true;
            }
        }
        bool lightsChanged = false;
        if (hud)
        {
            if (cornell && IsRaster(mode))
            {
                room.TransparencyControls(input, cfg);
                if (room.HasField())
                    Examples_Text(input, room.FieldLabel());
                else if (sceneLights && room.preset != Preset::Glow)
                    Examples_Text(input, room.bake && hasRT ? "APV     Baking room" : "APV     No field");
            }
            lightsChanged = Examples_Button(input, sceneLights ? "Lights on" : "Lights off");
            if (lightsChanged)
            {
                sceneLights = !sceneLights;
                input.wantResizeOrRebuild |= cornell;
            }
            Examples_SameLine(input);
            if (Examples_Button(input, blocker ? "Blocker on" : "Blocker off"))
            {
                blocker = !blocker;
                input.wantResizeOrRebuild = true;
            }
            header("MEDIUM");
            char const* sourceName = source == Source::Static ? "Static"
                : source == Source::Dynamic                   ? "Dynamic"
                                                              : "Mixed";
            if (frameSubmitted && Examples_Button(input, Format("Density   {}", sourceName)))
            {
                source = source == Source::Static ? Source::Dynamic
                    : source == Source::Dynamic   ? Source::Mixed
                                                  : Source::Static;
                input.wantResizeOrRebuild = true;
            }
            if (clip.frames.size() > 1 && frameSubmitted)
            {
                Examples_SameLine(input);
                if (Examples_Button(input, playing ? "[Space] Pause" : "[Space] Play"))
                    playing = !playing;
                if (Examples_Slider(input, "Frame", clipFrame, 0, float(clip.frames.size()), 0.05f, "", true, 2))
                {
                    playing = false;
                    reset = true;
                }
            }
            reset |= Examples_Slider(input, "Extinction", volumes[0].densityScale, 0, importedGrid ? 16 : 5, 0.05f, "",
                                     true, 2);
            reset |= Examples_Slider(input, "Emission", emission, 0, maxEmission, 0.05f, "", true, 2);
            reset |= Examples_Slider(input, "Phase g", volumes[0].anisotropy, -0.9f, 0.9f, 0.05f, "", true, 2);
            if (Examples_Button(input, volumes[0].selfShadowing ? "Self shadow on" : "Self shadow off"))
                volumes[0].selfShadowing = !volumes[0].selfShadowing;
            header("INTEGRATION");
        }
        if (IsProgressivePT(mode))
        {
            if (hud)
            {
                Examples_Text(input, Format("Path tracing   {} spp", ubo.accumulatedFrames));
                reset |= QualitySlider(input, "SPP/frame", samplesPerFrame, 1, 16);
                reset |= QualitySlider(input, "Bounces", ubo.ptMaxBounces, 0, 32);
                reset |= QualitySlider(input, "Shadow spp", ubo.ptFogShadowSamples, 1, 16);
            }
        }
        else if (!offscreen)
            PreviewControls(input, hud, mode, cfg, ubo, room, *ctx.device.Get());
        if (hud)
        {
            header("CAMERA");
            Examples_Text(input, "Drag orbit  /  RMB pan  /  Wheel zoom");
            Examples_Text(input, "WASD move   /  R reset  /  H hide HUD");
        }
        Examples_PopScale(input);
        volumes[1].densityScale = volumes[0].densityScale;
        volumes[1].anisotropy = volumes[0].anisotropy;
        volumes[1].selfShadowing = volumes[0].selfShadowing;
        if (input.wantResizeOrRebuild)
        {
            Examples_ResetRenderer(ctx);
            PrepareTextures(gpu, clip, source);
            if (cornell)
            {
                room.blocker = blocker;
                room.lights = sceneLights;
                String error = room.Prepare(ctx, gpu, IsRaster(mode));
                if (testCornell && error.empty() && !room.HasField())
                    error = "--test-cornell needs inline ray tracing or a matching --apv-load file.";
                if (!error.empty())
                {
                    std::fprintf(stderr, "%s\n", error.c_str());
                    Examples_DestroyVulkan(window, ctx);
                    return 1;
                }
            }
        }
        clipFrame = std::fmod(clipFrame, float(clip.frames.size()));
        auto index = size_t(clipFrame);
        auto const& a = clip.frames[index];
        auto const& b = clip.frames[(index + 1) % clip.frames.size()];
        Array<uint32_t, 2> dynamic{};
        if (source != Source::Static)
            dynamic = UpdateFrames(gpu, clip, index);
        for (size_t i = 0; i < placements.size(); ++i)
        {
            auto& volume = volumes[i];
            volume.emissionColor = emission * float3(1.0f, 0.24f, 0.045f);
            volume.albedo = placements[i].albedo * albedoScale;
            bool mutableTexture = source == Source::Dynamic || (source == Source::Mixed && i == 1);
            volume.densityTexture = mutableTexture ? dynamic[0] : a.texture.index;
            volume.nextDensityTexture = mutableTexture ? dynamic[1] : b.texture.index;
            volume.frameBlend = clipFrame - float(index);
            volume.maxDensity = std::max(a.maximum, b.maximum);
            auto size = placements[i].boundsMax - placements[i].boundsMin;
            volume.boundsMin = placements[i].boundsMin + size * clip.domainMin;
            volume.boundsMax = placements[i].boundsMin + size * clip.domainMax;
        }
        uint32_t volumeCount = uniform || (!cornell && importedGrid && source != Source::Mixed) ? 1u : 2u;
        if (!cornell && importedGrid && source == Source::Mixed)
        {
            const float3 size = 0.62f * (placements[0].boundsMax - placements[0].boundsMin);
            for (uint32_t i = 0; i < volumeCount; ++i)
            {
                volumes[i].boundsMin = {(i ? 1.5f : -1.5f) - 0.5f * size.x, 0.05f, -0.5f * size.z};
                volumes[i].boundsMax = volumes[i].boundsMin + size;
            }
        }
        if (std::memcmp(volumes, submitted.data(), sizeof(volumes)) != 0 || blocker != previousBlocker ||
            lightsChanged || gpu.GetVolumeCount() != volumeCount || (cornell && input.wantResizeOrRebuild))
        {
            if (cornell)
                room.Submit(gpu, {volumes, volumeCount});
            else
                SubmitScene(gpu, floor, box, blocker, sceneLights, {volumes, volumeCount}, lamps, 0,
                            testDepth ? 3.5f / captureSize.y : 0.f);
            submitted = std::to_array(volumes);
            previousBlocker = blocker;
            reset = true;
        }
        if (input.wantResizeOrRebuild)
        {
            auto* r = ctx.renderer.get();
            r->BeginSetup();
            cfg.renderExtent = offscreen ? captureSize : Examples_RenderExtent(r->GetSwapchainExtent());
            auto scene = CreateGPUSceneRendererResources(r, &gpu);
            BuildGPUSceneUpdatePass(r, scene);
            RendererOutputs out;
            if (cornell && IsRaster(mode))
            {
                // No GTAO multiplier on the baked field. Only panes need temporal alpha coverage.
                RasterFeature features[] = {TAAFeature(&taa)};
                const bool accumulate = room.panes && !grid.display && !cfg.oitView;
                BuildRasterRenderGraph(r, &ubo, scene, cfg, out, {features, accumulate ? 1u : 0u});
            }
            else
                Example_BuildExampleRenderer(mode, r, &ubo, scene, cfg, out);
            if (metrics)
                fields.Read(r, out, grid, testDepth);
            if (test)
            {
                CHECK(out.aovFormat == RHIResourceFormat::R16G16B16A16SignedFloat);
                readback = Examples_ReadbackColor(r, out.diffuse, cfg.renderExtent, 8);
            }
            else if (!testCornell && !testHistory && !testThin && !testDepth)
            {
                auto image = Examples_BuildTonemappingPass(r, &ubo, out, !offscreen);
                if (offscreen)
                    readback = Examples_ReadbackRGBA8(r, image, cfg.renderExtent);
                else
                    RenderUtils::createCSDebugTextPassBackBuffer(r, "Controls", Examples_HudLines(input));
            }
            r->EndSetup();
            if (profile)
            {
                r->DbgGetGraph(nodes, edges);
                fusedFog = out.fogGrid.width && std::ranges::none_of(nodes, [](auto const& node)
                    { return node.used && node.name == "Froxel composite"; });
            }
            input.wantResizeOrRebuild = false;
            reset = true;
        }
        if (reset)
            ubo.accumulatedFrames = 0;
        ubo.ptSamplesPerPixel = IsProgressivePT(mode) ? samplesPerFrame : 1u;
        if (offscreen)
            ubo.ptSamplesPerPixel = std::min(ubo.ptSamplesPerPixel, captureSamples - ubo.accumulatedFrames);
        auto frame = ctx.renderer->GetFrame();
        if (testHistory)
        {
            if (frame == 2) camera.center.x += .4f;
            if (frame == 3) ++ubo.ptDenoiseHistoryEpoch;
            if (frame == 4 || frame == 5)
            {
                auto surface = gpu.GetReprojectionHistoryKey();
                auto fog = gpu.GetReprojectionHistoryKey(GPUScene::HistoryDomain::Froxel);
                SubmitScene(gpu, floor, box, blocker, sceneLights, {volumes, volumeCount}, lamps, frame == 4 ? .0005f : .1f);
                CHECK(gpu.GetReprojectionHistoryKey() != surface);
                CHECK(gpu.GetReprojectionHistoryKey(GPUScene::HistoryDomain::Froxel) == fog);
            }
            ortho = frame >= 6;
        }
        if (testDepth)
        {
            if (frame == 2) camera.center.x += .85f;
            ortho = frame >= 3;
        }
        gpu.UpdateUBO(ubo);
        Examples_UpdateCameraUBO(ubo, ctx.renderer.get(), camera, cfg);
        if (test || testHistory || testDepth)
        {
            ubo.cameraProjection = uint32_t(ortho ? CameraProjection::Orthographic : CameraProjection::Perspective);
            auto proj = ortho ? glm::orthoRH_ZO(-5.f, 5.f, -3.f, 3.f, 100.f, camera.zNear) : camera.proj;
            float sign = frame & 1 ? -1.f : 1.f;
            UpdateRendererCameraUBO(ubo, frame, camera.view, proj, {sign * .5f / captureSize.x, -sign * .75f / captureSize.y});
            if (test) CheckFogCulling(ubo, gpu);
        }
        if (profile)
        {
            auto* r = ctx.renderer.get();
            r->BeginExecute();
            float ns = 0;
            auto stamps = r->DbgProfilePassTiming(r->GetSync(), ns);
            double ms = 0;
            for (auto& node : nodes)
            {
                if (frame < 8 || !node.used || 2u * node.handle + 1 >= stamps.size() ||
                    !(node.name.starts_with("Froxel ") || node.name.starts_with("Volume single scattering") ||
                      node.name == "Volume upsample and composite"))
                    continue;
                auto a = stamps[node.handle * 2], b = stamps[node.handle * 2 + 1];
                if (b > a)
                    ms += (b - a) * double(ns) * 1e-6;
            }
            if (ms > 0)
                times.push_back(ms);
            r->ExecuteFrame();
            r->EndExecute();
        }
        else if (offscreen)
            Examples_NewFrame(ctx.renderer.get());
        else
            Examples_NewFrame(window, ctx);
        frameSubmitted = ctx.renderer->GetFrame() != frame;
        if (frameSubmitted)
            ubo.accumulatedFrames += ubo.ptSamplesPerPixel;
        if (test && frameSubmitted)
        {
            ctx.renderer->WaitForFrame();
            fields.Check(ctx.renderer.get(), grid.display);
            CheckSlabs(ctx.renderer->DerefResource(readback).Get<RHIBuffer*>()->Map<uint16_t>(), captureSize,
                       fields.grid, ubo, ortho);
            if (ortho)
                break;
            ortho = true;
            ubo.accumulatedFrames = 0;
        }
        else if (testThin && frameSubmitted)
        {
            if (ubo.accumulatedFrames == 1 || ubo.accumulatedFrames == captureSamples)
            {
                ctx.renderer->WaitForFrame();
                fields.Check(ctx.renderer.get(), grid.display);
                auto* cells = ctx.renderer->DerefResource(fields.cells).Get<RHIBuffer*>()->Map<uint16_t>();
                float expected = emission * volumes[0].densityScale;
                for (uint32_t i = 0; i < fields.grid.width * fields.grid.height; ++i)
                {
                    float red = glm::unpackHalf1x16(cells[4 * i]);
                    CHECK_MSG(std::abs(red - expected) <= 6e-8f, "Thin fog source {} expected {} at cell {}", red, expected, i);
                }
                if (ubo.accumulatedFrames == captureSamples) break;
            }
        }
        else if (testDepth && frameSubmitted)
        {
            ctx.renderer->WaitForFrame();
            fields.Check(ctx.renderer.get(), grid.display);
            fields.CheckDepth(ctx.renderer.get(), ubo, ortho);
            if (frame == 4) break;
        }
        else if (testHistory && frameSubmitted)
        {
            ctx.renderer->WaitForFrame();
            auto [left, right] = fields.Check(ctx.renderer.get(), grid.display);
            auto rejected = left.x + right.x;
            auto cells = fields.grid.width * fields.grid.height * fields.grid.slices;
            if (!grid.UseHistory() || frame == 0 || frame == 3 || frame == 5 || frame == 6)
            {
                CHECK(rejected == cells);
            }
            else if (frame == 2)
            {
                CHECK(rejected > 0 && rejected < cells);
            }
            else
            {
                CHECK(rejected == 0 && left.y + right.y > 0);
            }
            if (frame == 7)
            {
                Println("Froxel history: jitter, camera motion, cut, slow/fast sun and projection change passed.");
                break;
            }
        }
        else if (testCornell && frameSubmitted)
        {
            // Both spots face the walls. Check direct isolation, the two colors,
            // then toggle only fog's APV contribution without changing the room.
            ctx.device->WaitIdle();
            auto [left, right] = fields.Check(ctx.renderer.get(), grid.display);
            if (grid.display == 10 || !grid.probeLighting)
            {
                CHECK(left == glm::dvec3(0) && right == glm::dvec3(0));
            }
            else
            {
                CHECK(left.x > left.y && right.y > right.x);
            }
            if (grid.display == 10)
                grid.display = 11;
            else if (grid.display == 11)
            {
                grid.display = 0;
                grid.probeLighting = false;
            }
            else if (!grid.probeLighting)
                grid.probeLighting = true;
            else
            {
                Println("Cornell APV direct isolation, wall colors and fog toggle passed.");
                break;
            }
            input.wantResizeOrRebuild = true;
        }
        else if (offscreen && frameSubmitted && ubo.accumulatedFrames >= captureSamples)
        {
            ctx.device->WaitIdle();
            if (metrics)
                fields.Check(ctx.renderer.get(), grid.display);
            auto* pixels = ctx.renderer->DerefResource(readback).Get<RHIBuffer*>()->Map<unsigned char>();
            CHECK(stbi_write_png(capture->second.c_str(), cfg.renderExtent.x, cfg.renderExtent.y, 4, pixels, 0));
            break;
        }
    }
    if (!times.empty())
    {
        std::sort(times.begin(), times.end());
        std::fprintf(stderr, "Fog gpu ms median %.4f p95 %.4f (%zu frames)%s\n", times[times.size() / 2],
                     times[(times.size() * 95 - 1) / 100], times.size(),
                     fusedFog ? " excluding composition in Lighting" : "");
    }
    Examples_DestroyVulkan(window, ctx);
    return 0;
}
