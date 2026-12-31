// Headless visibility-buffer repro. Every completed fence leaves evidence before the next test starts.
#include <Core/LogSink.hpp>
#include <Renderer/Rasterizer.hpp>
#include <Renderer/Shaders/RasterParams.h>
#include <argh.h>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <stb_image_write.h>
#include "Examples.hpp"

namespace
{
    namespace fs = std::filesystem;

    std::string Utf8(fs::path const& path)
    {
        auto bytes = path.u8string();
        return {reinterpret_cast<char const*>(bytes.data()), bytes.size()};
    }

    struct Evidence
    {
        fs::path dir;
        std::ofstream log;
        std::atomic_uint prints{}, faults{};

        static void Write(void* data, LogLevel level, const char* tag, double seconds, const char* message)
        {
            auto& e = *static_cast<Evidence*>(data);
            if (level == LogInfo && StringView(tag) == "VkDebugLayer" &&
                StringView(message).find("[VBD]") != StringView::npos)
            {
                ++e.prints;
                if (StringView(message).find("[VBD] INVALID") != StringView::npos)
                    ++e.faults;
            }
            // The process can terminate inside a submit or fence wait. Flush each line under the log lock.
            e.log << seconds << " " << format_as<false>(level) << " " << tag << " " << message << std::endl;
        }

        ~Evidence() { Foundation_SetLogSink(nullptr, nullptr); }

        bool Save(char const* view, RHIExtent2D size, unsigned char* image, uint32_t const* visibility,
                  uint32_t const* ids) const
        {
            auto save = [&](char const* suffix, void const* data)
            {
                std::ofstream file(dir / (std::string(view) + suffix), std::ios::binary);
                file.write(static_cast<const char*>(data), size_t(size.x) * size.y * 4);
                file.close();
                return file.good();
            };
            if (visibility && (!save(".visibility.r32", visibility) || !save(".instances.r32", ids)))
                return false;

            // The alpha channel of the base-color target contains roughness.
            for (size_t i = 0; i < size_t(size.x) * size.y; ++i)
                image[i * 4 + 3] = 255;
            std::ofstream png(dir / (std::string(view) + ".png"), std::ios::binary);
            auto write = [](void* file, void* src, int n)
            { static_cast<std::ofstream*>(file)->write(static_cast<const char*>(src), n); };
            int result = stbi_write_png_to_func(write, &png, size.x, size.y, 4, image, 0);
            png.close();
            return result && png.good();
        }
    };

    // Same ground and box geometry, initial stack and camera as JoltPhysics, with fixed poses.
    constexpr uint32_t kInstances = 1 + 5 * 10 * 5;
    struct Scene
    {
        uint32_t triangles[2]{};

        explicit Scene(GPUScene& gpu)
        {
            auto upload = [&](FImportedMesh mesh, uint32_t i)
            {
                mesh.Optimize();
                mesh.ClusterizeDAG();
                mesh.Quantize();
                CHECK(mesh.dag.meshlets.size() == 1);
                triangles[i] = mesh.dag.meshlets[0].triCount;
                GeometryHandle handle;
                CHECK(gpu.Upload(mesh, handle) == GPUScene::Result::Ready);
                return handle.index;
            };
            auto ground = upload(Examples_MakePlaneMesh(100), 0);
            auto box = upload(Examples_MakeBoxMesh(1), 1);
            gpu.Join();
            auto scene = gpu.BeginScene(kInstances, 2, 1);
            scene.lights[0] = {.flags = kGSLightTypeEnvironment, .color = {.45f, .55f, .7f}, .power = 1};
            scene.materials[0] = {.baseColorFactor = {.32f, .34f, .38f, 1}, .roughnessFactor = .9f};
            scene.materials[1] = {.baseColorFactor = {.2f, .6f, .9f, 1}, .roughnessFactor = .5f};
            scene.instances[0] = {.resourceIndex = ground};
            uint32_t i = 1;
            for (int x = 0; x < 5; ++x)
                for (int y = 0; y < 10; ++y)
                    for (int z = 0; z < 5; ++z)
                        scene.instances[i++] = {.transform = {x * 1.5f - 3, y * 1.5f + 5, z * 1.5f - 3},
                                                .materialIndex = 1,
                                                .resourceIndex = box};
            gpu.EndScene(scene, 0u);
            LOG(VBD, LogInfo, "instances={} ground/box offsets={:#x}/{:#x} triangles={}/{}", kInstances,
                gpu.GetInstance(0).resourceOffset, gpu.GetInstance(1).resourceOffset, triangles[0], triangles[1]);
        }

        bool Check(char const* name, RHIExtent2D size, uint32_t const* ids, uint32_t const* visibility) const
        {
            uint32_t hits = 0, invalid = 0, boxes = 0;
            for (uint32_t i = 0; i < size.x * size.y; ++i)
            {
                auto id = ids[i];
                uint32_t word = visibility ? visibility[i] : 0;
                bool background = id == UINT32_MAX;
                hits += !background;
                boxes += id > 0 && id < kInstances;
                bool bad = !background && id >= kInstances;
                if (visibility)
                {
                    bad |= (word == 0) != background;
                    if (word)
                    {
                        // Each instance owns a single task with just lane zero populated.
                        uint32_t key = (word & (kVisibilityBackFace - 1)) - 1;
                        uint32_t lane = key / kMeshletMaxTriangles;
                        bad |= lane / kMeshWorkGroupSize >= kInstances || lane % kMeshWorkGroupSize != 0 ||
                            key % kMeshletMaxTriangles >= triangles[id != 0];
                    }
                }
                if (bad && invalid++ < 8)
                    LOG(VBD, LogError, "invalid pixel=({},{}) word={:#010x} instance={}", i % size.x, i / size.x, word,
                        id);
            }
            LOG(VBD, LogInfo, "{} covered={} boxes={} invalid={}", name, hits, boxes, invalid);
            return boxes && !invalid;
        }
    };

    struct View
    {
        char const* name;
        uint32_t channel;
    };
    constexpr View views[]{{"triangles", 0}, {"barycentrics", 2}, {"base", UINT32_MAX}};

    bool Capture(ExampleVulkanContext& ctx, GPUScene& gpu, Scene const& scene, RendererConfig cfg, View view,
                 uint32_t frames, Evidence& evidence)
    {
        LOG(VBD, LogInfo, "BEGIN {} setup", view.name);
        Examples_ResetRenderer(ctx);
        auto* r = ctx.renderer.get();
        auto size = cfg.renderExtent;
        bool raw = view.channel != UINT32_MAX;
        RasterMaterialCapture capture;
        cfg.viewFlags = raw ? ViewFlagsBits::VisibilityBuffer : ViewFlagsBits::BaseColor;
        // Base color deliberately uses the regular resolve PSO, without MATERIAL_CHECK.
        cfg.materialCapture = raw ? &capture : nullptr;
        RendererUBO ubo{};
        ubo.visibilityDebug = raw ? view.channel : 0;
        FExampleOrbitCamera camera{.center = {0, 7, 0},
                                   .radius = 25,
                                   .rot = angleAxis(radians(-20.f), float3(1, 0, 0)),
                                   .zNear = .01f,
                                   .fovY = radians(45.f)};
        r->BeginSetup();
        auto resources = CreateGPUSceneRendererResources(r, &gpu);
        RendererOutputs out{};
        BuildRasterRenderGraph(r, &ubo, resources, cfg, out, {});
        auto color = Examples_ReadbackRGBA8(r, raw ? out.debugOutput : out.baseColorRoughness, size);
        auto ids = Examples_ReadbackRGBA8(r, out.instanceID, size);
        auto words = raw ? Examples_ReadbackRGBA8(r, capture.visibility, size) : kInvalidHandle;
        r->EndSetup();

        for (uint32_t i = 0; i < frames; ++i)
        {
            gpu.UpdateUBO(ubo);
            Examples_UpdateCameraUBO(ubo, r, camera, cfg);
            LOG(VBD, LogInfo, "{} frame={} submitting", view.name, i);
            Examples_NewFrame(r);
            LOG(VBD, LogInfo, "{} frame={} submitted, waiting for GPU", view.name, i);
            r->WaitForFrame();
            LOG(VBD, LogInfo, "{} frame={} GPU complete", view.name, i);
            auto read = [&](ResourceHandle h) { return r->DerefResource(h).Get<RHIBuffer*>()->Map<uint32_t>(); };
            auto* instance = read(ids);
            auto* visibility = raw ? read(words) : nullptr;
            bool valid = scene.Check(view.name, size, instance, visibility) && !evidence.faults.load();
            if ((i == 0 || !valid) &&
                !evidence.Save(view.name, size, reinterpret_cast<unsigned char*>(read(color)), visibility, instance))
            {
                LOG(VBD, LogError, "Failed to write {} evidence", view.name);
                return false;
            }
            if (!valid)
                return false;
        }
        LOG(VBD, LogInfo, "PASS {}", view.name);
        return true;
    }
} // namespace

int main(int argc, char** argv)
{
    argh::parser args(argc, argv, argh::parser::PREFER_PARAM_FOR_UNREG_OPTION);
    if (args[{"-h", "--help"}])
    {
        Println("ExampleRenderer_VisbilityBufferDebug [--view=all|triangles|barycentrics|base] [--frames=3]\n"
                "  --width=1280 --height=720 --no-occlusion --gpu=ID --list-gpus --out=directory");
        return 0;
    }
    if (args[{"-l", "--list-gpus"}])
    {
        Examples_InitVulkan(nullptr, argc, argv);
        return 0;
    }
    RendererConfig cfg{};
    uint32_t frames{};
    std::string selected;
    args("view", "all") >> selected;
    args("frames", 3u) >> frames;
    args("width", 1280u) >> cfg.renderExtent.x;
    args("height", 720u) >> cfg.renderExtent.y;
    if (args["no-occlusion"])
        cfg.cullFlags = CullFlagsBits::Frustum | CullFlagsBits::Backface;
    if (!frames || frames > 1000 || cfg.renderExtent.x < 16 || cfg.renderExtent.y < 16 || cfg.renderExtent.x > 8192 ||
        cfg.renderExtent.y > 8192 ||
        (selected != "all" && std::ranges::none_of(views, [&](View v) { return selected == v.name; })))
    {
        Println("Invalid view, frame count or extent. See --help.");
        return 2;
    }

    fs::path base = fs::u8path(SDL_GetBasePath());
    auto out = args.params().find("out");
    auto root = out == args.params().end() ? base / "Evidence" : fs::path(out->second);
    auto now = std::chrono::system_clock::now();
    auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
    Evidence evidence;
    evidence.dir = root / (selected + "-" + std::to_string(stamp));
    std::error_code ec;
    if (!fs::create_directories(evidence.dir, ec))
    {
        Println("Cannot create output directory: {}", ec.message());
        return 2;
    }
    evidence.log.open(evidence.dir / "run.log");
    if (!evidence.log)
        return 2;
    Foundation_SetLogSink(Evidence::Write, &evidence);
    LOG(VBD, LogInfo, "git={} view={} size={}x{} frames={} occlusion={} output={}", FOUNDATION_GIT_COMMIT_SHORT,
        selected, cfg.renderExtent.x, cfg.renderExtent.y, frames, !args["no-occlusion"], Utf8(evidence.dir));
    // The portable diagnostic build ships its own layer. No registry or global environment changes.
    auto layers = base / "Layers";
    bool shaderPrintf = fs::exists(layers / "VkLayer_khronos_validation.json");
    if (shaderPrintf)
    {
        SDL_setenv_unsafe("VK_LAYER_PATH", Utf8(layers).c_str(), 1);
        SDL_setenv_unsafe("VK_INSTANCE_LAYERS", "VK_LAYER_KHRONOS_validation", 1);
        SDL_setenv_unsafe("VK_LAYER_PRINTF_ONLY_PRESET", "1", 1);
        SDL_setenv_unsafe("VK_LAYER_PRINTF_ENABLE", "1", 1);
        SDL_setenv_unsafe("VK_LAYER_PRINTF_TO_STDOUT", "0", 1);
        SDL_setenv_unsafe("VK_LAYER_PRINTF_BUFFER_SIZE", "65536", 1);
    }
    LOG(VBD, LogInfo, "shader printf requested={} initializing Vulkan", shaderPrintf);
    auto ctx = Examples_InitVulkan(nullptr, argc, argv);
    auto const& props = static_cast<VulkanDevice*>(ctx.device.Get())->GetVkPhysicalDeviceProperties();
    LOG(VBD, LogInfo, "{} vendor={:#x} device={:#x} driver={:#x}", ctx.device->QueryDeviceString(), props.vendorID,
        props.deviceID, props.driverVersion);
    bool ok = ctx.device->GetCapabilities().meshShaders;
    bool missingPrintf = false;
    if (!ok)
    {
        LOG(VBD, LogError, "Mesh shaders required");
    }
    else
    {
        GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, {});
        Scene scene(gpu);
        for (View view : views)
        {
            if (selected != "all" && selected != view.name)
                continue;
            auto before = evidence.prints.load();
            if (!Capture(ctx, gpu, scene, cfg, view, frames, evidence))
            {
                ok = false;
                break;
            }
            if (shaderPrintf && evidence.prints.load() == before)
            {
                LOG(VBD, LogWarn, "{} received no shader printf markers", view.name);
                missingPrintf = true;
            }
        }
        Examples_DestroyVulkan(nullptr, ctx);
    }
    LOG(VBD, LogInfo, "RESULT {} shader_messages={} shader_errors={}",
        !ok ? "FAIL"
            : missingPrintf ? "INCOMPLETE"
                            : "PASS",
        evidence.prints.load(), evidence.faults.load());
    return !ok ? 1 : missingPrintf ? 3 : 0;
}
