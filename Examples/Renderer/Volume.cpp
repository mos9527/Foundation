// GPUScene fog from static baked frames or two CPU-updated 3D textures.
// --source=static|dynamic|mixed, --frame=0.5, --fps=4. --density-dds accepts a 3D DDS or
// a directory of lexically ordered frames. Captures hold the requested frame while accumulating.
// --nvdb=file-or-directory bakes float density on the CPU. --grid selects a grid, --bake-res caps the longest axis.
// --capture=image.png renders offscreen. --mode=progressive|realtime|raster,
// --samples is the capture target. Preview: --fog-scale=25 (1-100 percent), --view-steps, --shadow-steps.
// --self-shadowing attenuates direct light inside each volume in all three modes.
// Raster: --no-ray-shadows.
// Progressive: --spp (per frame), --bounces, --fog-shadow-samples.
// --emission scales a warm glow. --no-lights turns off the sun and environment. --albedo scales scattering (0..1).
#include <Renderer/GPUScene.hpp>
#include <Resource/Texture.hpp>
#include <Asset/Importer/Volume.hpp>
#include <argh.h>
#include <cstring>
#include <filesystem>
#include <glm/gtc/noise.hpp>
#include <stb_image_write.h>
#include "Examples.hpp"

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
                     Span<const GSVolume> volumes)
    {
        auto tables = gpu.BeginScene(blocker ? 2u : 1u, 2u, sceneLights ? 2u : 1u, false, uint32_t(volumes.size()));
        std::copy(volumes.begin(), volumes.end(), tables.volumes.begin());
        tables.instances[0] = GSInstance{.resourceIndex = floor.index};
        if (blocker)
            tables.instances[1] = GSInstance{.transform = {-2.2f, 1.35f, -0.4f},
                                             .scale = {0.35f, 2.7f, 1.2f},
                                             .materialIndex = 1,
                                             .resourceIndex = box.index};
        tables.materials[0] = GSMaterial{.baseColorFactor = {0.37f, 0.39f, 0.43f, 1}, .roughnessFactor = 0.9f};
        tables.materials[1] = GSMaterial{.baseColorFactor = {0.18f, 0.22f, 0.29f, 1}, .roughnessFactor = 0.7f};
        tables.lights[0] = GSLight{
            .flags = kGSLightTypeEnvironment, .color = {0.42f, 0.58f, 0.85f}, .power = sceneLights ? 0.25f : 0.0f};
        if (sceneLights)
            tables.lights[1] = GSLight{.flags = kGSLightTypeDirectional | to_integer(GSLightFlagsBits::UseShadow),
                                       .color = {1.0f, 0.84f, 0.65f},
                                       .power = 4.0f,
                                       .direction = normalize(float3(1.0f, -0.65f, 0.3f)),
                                       .params = {0.045f, 0, 0, 0}};
        gpu.EndScene(tables);
    }

    bool QualitySlider(ExampleInputState& input, StringView label, uint32_t& value, uint32_t minimum, uint32_t maximum)
    {
        float v = float(value);
        if (!Examples_Slider(input, label, v, float(minimum), float(maximum), 1.0f, ""))
            return false;
        value = uint32_t(v);
        return true;
    }

    ResourceHandle Readback(Renderer* r, ResourceHandle image, RHIExtent2D size)
    {
        auto buffer = r->CreateResource("Capture",
                                        RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Readback,
                                                                   .hostAccess = RHIResourceHostAccess::ReadWrite,
                                                                   .coherent = true},
                                                      .usage = RHIBufferUsageBits::TransferDestination,
                                                      .size = size_t(size.x) * size.y * 4});
        r->CreatePass(
            "Capture volume example", RHIDeviceQueueType::Graphics, 0,
            [=](PassHandle p, Renderer* g)
            {
                g->MakePassUncullable(p);
                g->BindTextureCopySrc(p, image, RHITextureSubresourceRange::Create());
                g->BindBufferCopyDst(p, buffer);
            },
            [=](PassHandle, Renderer* g, RHICommandList* cmd)
            {
                cmd->CopyImageToBuffer(g->DerefResource(image).Get<RHITexture*>(), RHITextureLayout::TransferSrc,
                                       g->DerefResource(buffer).Get<RHIBuffer*>(),
                                       {{{.srcLayer = {.aspect = RHITextureAspectFlagBits::Color, .layerCount = 1},
                                          .extent = {size.x, size.y, 1}}}});
            });
        return buffer;
    }
} // namespace

int main(int argc, char** argv)
{
    argh::parser args(argc, argv, argh::parser::PREFER_PARAM_FOR_UNREG_OPTION);
    auto capture = args.params().find("capture");
    bool offscreen = capture != args.params().end();
    BakedClip clip;
    std::filesystem::path ddsSource;
    if (auto file = args.params().find("density-dds"); file != args.params().end())
        ddsSource = file->second.c_str();
    auto nvdb = args.params().find("nvdb");
    bool importedGrid = nvdb != args.params().end();
    float3 importedSize{1};
    if (importedGrid)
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
        : SDL_CreateWindow(FOUNDATION_APPLICATION_TITLE("Volume Scattering"), 960, 640, Examples_SDLWindowFlagsVulkan);
    CHECK(offscreen || window);
    auto ctx = Examples_InitVulkan(window, argc, argv);
    GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, GPUSceneDesc{});
    auto floor = UploadMesh(gpu, Examples_MakePlaneMesh(24));
    auto box = UploadMesh(gpu, Examples_MakeBoxMesh(1));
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
    bool playing = !offscreen && !args.params().contains("frame");
    bool blocker = !importedGrid && !args["no-blocker"];
    bool sceneLights = !args["no-lights"];
    float emission = 0, albedoScale = 1;
    CHECK(args("emission", 0.0f) >> emission);
    CHECK(std::isfinite(emission) && emission >= 0);
    const float maxEmission = std::max(8.0f, emission);
    CHECK(args("albedo", 1.0f) >> albedoScale);
    CHECK(albedoScale >= 0 && albedoScale <= 1);
    GSVolume volumes[] = {
        {{-1.7f, 0.05f, -1.25f}, 2.0f, {0.9f, 4.4f, 1.1f}, 1, {0.96f, 0.97f, 0.99f}, 0.35f},
        {{1.0f, 0.05f, -0.85f}, 2.0f, {2.5f, 2.4f, 0.55f}, 1, {0.80f, 0.90f, 0.98f}, 0.35f},
    };
    if (importedGrid)
    {
        float3 size = importedSize * (4.2f / std::max({importedSize.x, importedSize.y, importedSize.z}));
        volumes[0].boundsMin = {-0.5f * size.x, 0.05f, -0.5f * size.z};
        volumes[0].boundsMax = volumes[0].boundsMin + size;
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
    ubo.ptMaxBounces = quality("bounces", 5, 0, 32);
    ubo.ptFogShadowSamples = quality("fog-shadow-samples", ubo.ptFogShadowSamples, 1, 16);
    ubo.fogViewSteps = quality("view-steps", ubo.fogViewSteps, 1, 256);
    ubo.fogShadowSteps = quality("shadow-steps", ubo.fogShadowSteps, 1, 64);
    ubo.adaptiveThreshold = 0;
    RendererConfig cfg{};
    cfg.fogRenderScalePercent = quality("fog-scale", cfg.fogRenderScalePercent, 1, 100);
    cfg.ptShaderExecutionReordering = !args["no-ser"];
    bool const hasRT = ctx.device->GetCapabilities().raytracingInline;
    ExampleRenderer mode = hasRT ? ExampleRenderer::ProgressivePT : ExampleRenderer::Raster;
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
    CHECK(hasRT || IsRaster(mode));
    volumes[0].selfShadowing = args["self-shadowing"];
    args("density", importedGrid ? 9.0f : 2.0f) >> volumes[0].densityScale;
    CHECK(volumes[0].densityScale >= 0 && std::isfinite(volumes[0].densityScale));
    uint32_t captureSamples = 64;
    args("samples", 64u) >> captureSamples;
    captureSamples = std::max(1u, captureSamples);
    ResourceHandle readback = kInvalidHandle;
    cfg.viewFlags = hasRT && !args["no-ray-shadows"] ? ViewFlagsBits::EnableRasterRTShadows : ViewFlagsBits{};
    FExampleOrbitCamera camera{.center = {0, 1.85f, 0},
                               .radius = 8.8f,
                               .rot = angleAxis(radians(-10.0f), float3(1, 0, 0)),
                               .fovY = radians(40.0f)};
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
        Examples_BeginControls(input);
        Examples_PushScale(input, 1);
        Examples_Text(input,
                      IsProgressivePT(mode) ? Format("Volume scattering | {} spp", ubo.accumulatedFrames)
                                            : String("Volume scattering | single scattering"));
        char const* sourceName = source == Source::Static ? "Static textures"
            : source == Source::Dynamic                   ? "Dynamic textures"
                                                          : "Mixed";
        if (frameSubmitted && Examples_Button(input, Format("Density source: {}", sourceName)))
        {
            source = source == Source::Static ? Source::Dynamic
                : source == Source::Dynamic   ? Source::Mixed
                                              : Source::Static;
            input.wantResizeOrRebuild = true;
        }
        if (clip.frames.size() > 1 && frameSubmitted)
        {
            if (Examples_Button(input, playing ? "Pause bake" : "Play bake"))
                playing = !playing;
            if (playing)
            {
                clipFrame = float(std::fmod(clipFrame + double(dt) * clipFPS, double(clip.frames.size())));
                reset = true;
            }
            if (Examples_Slider(input, "Baked frame", clipFrame, 0, float(clip.frames.size()), 0.05f, ""))
            {
                playing = false;
                reset = true;
            }
        }
        if (hasRT && Examples_RendererSwitchButton(input, mode))
            input.wantResizeOrRebuild = true;
        reset |= Examples_Slider(input, "Extinction", volumes[0].densityScale, 0, importedGrid ? 16 : 5, 0.05f);
        reset |= Examples_Slider(input, "Emission", emission, 0, maxEmission, 0.05f);
        bool lightsChanged = Examples_Button(input, sceneLights ? "Turn scene lights off" : "Turn scene lights on");
        if (lightsChanged)
            sceneLights = !sceneLights;
        if (Examples_Button(input, volumes[0].selfShadowing ? "Disable self shadowing" : "Enable self shadowing"))
            volumes[0].selfShadowing = !volumes[0].selfShadowing;
        reset |= Examples_Slider(input, "Phase g", volumes[0].anisotropy, -0.9f, 0.9f, 0.05f, "");
        if (IsProgressivePT(mode))
        {
            reset |= QualitySlider(input, "Samples per frame", samplesPerFrame, 1, 16);
            reset |= QualitySlider(input, "Path bounces", ubo.ptMaxBounces, 0, 32);
            reset |= QualitySlider(input, "Fog shadow samples", ubo.ptFogShadowSamples, 1, 16);
        }
        else
        {
            input.wantResizeOrRebuild |= QualitySlider(input, "Fog render scale (%)", cfg.fogRenderScalePercent, 1, 100);
            QualitySlider(input, "View march steps", ubo.fogViewSteps, 1, 256);
            QualitySlider(input, "Shadow march steps", ubo.fogShadowSteps, 1, 64);
        }
        volumes[1].densityScale = volumes[0].densityScale;
        volumes[1].anisotropy = volumes[0].anisotropy;
        volumes[1].selfShadowing = volumes[0].selfShadowing;
        if (Examples_Button(input, blocker ? "Remove shadow blocker" : "Add shadow blocker"))
        {
            blocker = !blocker;
            input.wantResizeOrRebuild = true;
        }
        Examples_Text(input, FExampleOrbitCamera::kControlsText);
        Examples_PopScale(input);
        if (input.wantResizeOrRebuild)
        {
            Examples_ResetRenderer(ctx);
            PrepareTextures(gpu, clip, source);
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
        uint32_t volumeCount = importedGrid && source != Source::Mixed ? 1u : 2u;
        if (importedGrid && source == Source::Mixed)
        {
            const float3 size = 0.62f * (placements[0].boundsMax - placements[0].boundsMin);
            for (uint32_t i = 0; i < volumeCount; ++i)
            {
                volumes[i].boundsMin = {(i ? 1.5f : -1.5f) - 0.5f * size.x, 0.05f, -0.5f * size.z};
                volumes[i].boundsMax = volumes[i].boundsMin + size;
            }
        }
        if (std::memcmp(volumes, submitted.data(), sizeof(volumes)) != 0 || blocker != previousBlocker ||
            lightsChanged || gpu.GetVolumeCount() != volumeCount)
        {
            SubmitScene(gpu, floor, box, blocker, sceneLights, {volumes, volumeCount});
            submitted = std::to_array(volumes);
            previousBlocker = blocker;
            reset = true;
        }
        if (input.wantResizeOrRebuild)
        {
            auto* r = ctx.renderer.get();
            r->BeginSetup();
            cfg.renderExtent = offscreen ? RHIExtent2D{720, 480} : Examples_RenderExtent(r->GetSwapchainExtent());
            auto scene = CreateGPUSceneRendererResources(r, &gpu);
            BuildGPUSceneUpdatePass(r, scene);
            RendererOutputs out;
            Example_BuildExampleRenderer(mode, r, &ubo, scene, cfg, out);
            auto image = Examples_BuildTonemappingPass(r, &ubo, out, !offscreen);
            if (offscreen)
                readback = Readback(r, image, cfg.renderExtent);
            else
                RenderUtils::createCSDebugTextPassBackBuffer(r, "Controls", Examples_HudLines(input));
            r->EndSetup();
            input.wantResizeOrRebuild = false;
            reset = true;
        }
        if (reset)
            ubo.accumulatedFrames = 0;
        ubo.ptSamplesPerPixel = IsProgressivePT(mode) ? samplesPerFrame : 1u;
        if (offscreen)
            ubo.ptSamplesPerPixel = std::min(ubo.ptSamplesPerPixel, captureSamples - ubo.accumulatedFrames);
        gpu.UpdateUBO(ubo);
        Examples_UpdateCameraUBO(ubo, ctx.renderer.get(), camera, cfg);
        auto frame = ctx.renderer->GetFrame();
        if (offscreen)
            Examples_NewFrame(ctx.renderer.get());
        else
            Examples_NewFrame(window, ctx);
        frameSubmitted = ctx.renderer->GetFrame() != frame;
        if (frameSubmitted)
            ubo.accumulatedFrames += ubo.ptSamplesPerPixel;
        if (offscreen && ubo.accumulatedFrames >= captureSamples)
        {
            ctx.device->WaitIdle();
            auto* pixels = ctx.renderer->DerefResource(readback).Get<RHIBuffer*>()->Map<unsigned char>();
            CHECK(stbi_write_png(capture->second.c_str(), cfg.renderExtent.x, cfg.renderExtent.y, 4, pixels, 0));
            break;
        }
    }
    Examples_DestroyVulkan(window, ctx);
    return 0;
}
