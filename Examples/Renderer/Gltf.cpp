// Explore a glTF scene in its rest pose with an orbit camera.

// Usage: ExampleRenderer_Gltf model.glb [--frames=N]
#include <Asset/Importer/Curve.hpp>
#include <Asset/Importer/Gltf.hpp>
#include <Asset/Importer/Mesh.hpp>
#include <argh.h>
#include "Examples.hpp"
#ifndef __ANDROID__
#include <filesystem>
#include "Lightmap.hpp"
#endif

namespace
{
    struct Geometry
    {
        GeometryHandle handle{};
        FSerializedMesh mesh{GLOBAL_ALLOC};
        FSerializedCurve curve{};
        Vector<unsigned char> bytes{GLOBAL_ALLOC};
    };

    void UpdateWorld(Asset::FImportedScene& scene)
    {
        for (int i : scene.order)
        {
            auto& n = scene.nodes[i];
            n.world = (n.parent >= 0 ? scene.nodes[n.parent].world : mat4(1)) * n.rest.Matrix();
        }
    }

    bool Show(Asset::FImportedScene& scene, SDL_Window* window, ExampleVulkanContext& ctx, int frames,
              argh::parser const& args, String& error)
    {
        Vector<Geometry> geometry(scene.meshes.size(), GLOBAL_ALLOC);
        Vector<FSerializedTexture> textures(GLOBAL_ALLOC);
        Vector<TextureHandle> handles(scene.textures.size(), GLOBAL_ALLOC);
        textures.reserve(scene.textures.size());
        GPUScene gpu(ctx.device.Get(), ctx.jobs.get(), GLOBAL_ALLOC, {});
        gpu.GetTexture2DPool()->Reserve(uint32_t(gpu.GetTexture2DPool()->GetStats().activeBindings + handles.size()));
        for (size_t i = 0; i < handles.size(); ++i)
        {
            auto const& image = *scene.textures[i].image;
            textures.push_back(SerializedFromTexture(image));
            auto blobs = image.BlobReader();
            if (gpu.Upload(&blobs, textures.back(), handles[i]) != GPUScene::Result::InProgress)
                return false;
        }
        for (size_t i = 0; i < geometry.size(); ++i)
        {
            auto& src = scene.meshes[i];
            auto& dst = geometry[i];
            GPUScene::Result result;
            if (src.curve)
            {
                if (!Asset::PackCurve(*src.curve, dst.curve, dst.bytes))
                    return false;
                FBlobDeserializer blobs(dst.bytes);
                result = gpu.Upload(&blobs, dst.curve, dst.handle);
            }
            else
            {
                auto packed = Asset::PackMesh(src);
                dst.mesh = std::move(packed.first);
                dst.bytes = std::move(packed.second);
                FBlobDeserializer blobs(dst.bytes);
                result = gpu.Upload(&blobs, dst.mesh, dst.handle);
            }
            if (result != GPUScene::Result::InProgress)
                return false;
        }
        ExampleInputState input;
        while (gpu.Poll(0) == GPUScene::Result::InProgress)
        {
            if (window && Examples_PollEvents(window, ctx, input))
                return true;
            SDL_Delay(1);
        }
        for (auto h : handles)
            if (gpu.Query(h) != GPUScene::Result::Ready)
                return false;
        for (auto const& g : geometry)
            if (gpu.Query(g.handle) != GPUScene::Result::Ready)
                return false;
        const bool bake = !window;
        auto tables = gpu.BeginScene(uint32_t(scene.instances.size()), uint32_t(scene.materials.size()),
                                     bake ? uint32_t(scene.lights.size() + 1) : 2);
        for (size_t i = 0; i < scene.materials.size(); ++i)
        {
            tables.materials[i] = scene.materials[i];
            Asset::RemapTextures(tables.materials[i], [&](uint32_t index) { return handles[index].index; });
        }
        auto bounds = FSerializedBounds::Empty();
        for (size_t i = 0; i < scene.instances.size(); ++i)
        {
            auto const& instance = scene.instances[i];
            auto world = scene.nodes[instance.node].world;
            auto t = Asset::Transform::FromMatrix(world);
            auto const& mesh = scene.meshes[instance.mesh];
            tables.instances[i] = {.transform = t.position,
                                   .rotation = t.rotation,
                                   .scale = t.scale,
                                   .materialIndex = uint32_t(instance.material),
                                   .resourceIndex = geometry[instance.mesh].handle.index,
                                   .type = mesh.curve ? kGSInstanceTypeCurve : kGSInstanceTypeMesh};
            auto box = mesh.curve ? mesh.curve->bounds : geometry[instance.mesh].mesh.bounds;
            for (int mask = 0; mask < 8; ++mask)
                bounds += float3(world *
                                 float4(mask & 1 ? box.max.x : box.min.x, mask & 2 ? box.max.y : box.min.y,
                                        mask & 4 ? box.max.z : box.min.z, 1));
        }
#ifndef __ANDROID__
        if (bake)
        {
            SetLightmapLights(scene, tables.lights);
            gpu.EndScene(tables);
            return BakeGltfLightmap(scene, gpu, ctx, args, error);
        }
#endif
        tables.lights[0] = {.flags = kGSLightTypeEnvironment, .color = float3(.5f), .power = 1};
        tables.lights[1] = {.flags = kGSLightTypeDirectional,
                            .color = float3(1),
                            .power = 3,
                            .direction = normalize(float3(1, -2, -1))};
        gpu.EndScene(tables);
        FExampleOrbitCamera camera{.center = (bounds.min + bounds.max) * .5f,
                                   .radius = std::max(.1f, length(bounds.max - bounds.min) * 1.4f)};
        RendererUBO ubo{};
        RendererConfig cfg{};
        uint64_t previous = SDL_GetTicksNS();
        while (frames != 0)
        {
            Examples_BeginFrameInput(input);
            if (Examples_PollEvents(window, ctx, input))
                break;
            uint64_t now = SDL_GetTicksNS();
            camera.Update(input, float(now - previous) * 1e-9f);
            previous = now;
            if (input.wantResizeOrRebuild)
            {
                Examples_ResetRenderer(ctx);
                auto* r = ctx.renderer.get();
                r->BeginSetup();
                cfg.renderExtent = Examples_RenderExtent(r->GetSwapchainExtent());
                auto resources = CreateGPUSceneRendererResources(r, &gpu);
                BuildGPUSceneUpdatePass(r, resources);
                RendererOutputs out;
                Example_BuildExampleRenderer(ExampleRenderer::Raster, r, &ubo, resources, cfg, out);
                Examples_BuildTonemappingPass(r, &ubo, out, true);
                r->EndSetup();
                input.wantResizeOrRebuild = false;
            }
            gpu.UpdateUBO(ubo);
            Examples_UpdateCameraUBO(ubo, ctx.renderer.get(), camera, cfg);
            Examples_NewFrame(window, ctx);
            if (frames > 0)
                --frames;
        }
        return true;
    }
} // namespace

int main(int argc, char** argv)
{
#if !defined(__ANDROID__)
    if (argc < 2)
    {
        std::fprintf(
            stderr,
            "Usage: ExampleRenderer_Gltf model.gltf [--frames=N] [--bake-lightmap=file.flm [--unwrap | --grid] | "
            "--load-lightmap=file.flm] [--export=folder]\n");
        return 1;
    }
#endif
    argh::parser args(argc, argv);
    int frames = -1;
    args("frames", -1) >> frames;
#ifndef __ANDROID__
    const bool bake = args.params().contains("bake-lightmap");
    const bool load = args.params().contains("load-lightmap");
    if ((load && bake) || (args.params().contains("export") && !(load || bake)) ||
        args[{"bake-lightmap", "load-lightmap", "export"}])
    {
        std::fprintf(stderr,
                     "Use --bake-lightmap=file.flm or --load-lightmap=file.flm with optional --export=folder.\n");
        return 1;
    }
    if ((args["unwrap"] && args["grid"]) || (!bake && args[{"unwrap", "grid"}]))
    {
        std::fprintf(stderr, "Use --unwrap or --grid with --bake-lightmap. Reload uses the saved layout.\n");
        return 1;
    }
    if (load || bake)
    {
        namespace fs = std::filesystem;
        const auto& path = args.params().at(bake ? "bake-lightmap" : "load-lightmap");
        std::error_code ec;
        auto input = fs::u8path(argv[1]);
        auto field = fs::u8path(path);
        if (path.empty() || fs::equivalent(input, field, ec))
        {
            std::fprintf(stderr, "Choose a lightmap file separate from the source scene.\n");
            return 1;
        }
        if (args.params().contains("export"))
        {
            auto dir = fs::u8path(args.params().at("export"));
            for (auto name : {"LightmapUV.bin", "Receivers.glb", "Unlit.glb", "Unlit.exr", "Unlit.png", "Direction.exr",
                              "Irradiance.exr", "manifest.json"})
                if (dir.empty() || fs::equivalent(input, dir / name, ec) || fs::equivalent(field, dir / name, ec) ||
                    fs::absolute(dir / name).lexically_normal() == fs::absolute(field).lexically_normal())
                {
                    std::fprintf(stderr, "Choose an export directory that keeps the input files separate.\n");
                    return 1;
                }
        }
        Asset::FImportedScene scene;
        String error;
        if (!Asset::ImportGltf(argv[1], scene, error) || scene.instances.empty() || scene.environmentMap)
        {
            std::fprintf(stderr, "Lightmapping needs a triangle scene with a constant sky. %s\n", error.c_str());
            return 1;
        }
        UpdateWorld(scene);
        bool ok;
        if (load)
            ok = ExportGltfLightmap(scene, path.c_str(), args, error);
        else
        {
            using Layout = Asset::LightmapLayout;
            auto layout = args["unwrap"] ? Layout::Unwrap : args["grid"] ? Layout::Grid : Layout::Auto;
            if (!Asset::CookLightmapMeshes(scene, layout, error))
            {
                std::fprintf(stderr, "Lightmap cook failed. %s\n", error.c_str());
                return 1;
            }
            auto ctx = Examples_InitVulkan(nullptr, argc, argv);
            ok = Show(scene, nullptr, ctx, 0, args, error);
            Examples_DestroyVulkan(nullptr, ctx);
        }
        if (!ok)
            std::fprintf(stderr, "Lightmap failed. %s\n",
                         error.empty() ? "Check geometry and GPU uploads." : error.c_str());
        return ok ? 0 : 1;
    }
#endif
    SDL_Window* window =
        SDL_CreateWindow(FOUNDATION_APPLICATION_TITLE("glTF viewer"), 960, 640, Examples_SDLWindowFlagsVulkan);
    CHECK(window);
    auto ctx = Examples_InitVulkan(window, argc, argv);
    String path = argc > 1 ? String(argv[1]) : ctx.app->ResolveRelativePathBase("Data/Assets/Course.glb");
    Asset::FImportedScene scene;
    String error;
    bool ok = Asset::ImportGltf(path.c_str(), scene, error) && !scene.instances.empty();
    if (ok)
    {
        UpdateWorld(scene);
        ok = Show(scene, window, ctx, frames, args, error);
    }
    else
        std::fprintf(stderr, "Could not load geometry from %s. %s\n", path.c_str(), error.c_str());
    Examples_DestroyVulkan(window, ctx);
    return ok ? 0 : 1;
}
