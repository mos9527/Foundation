#include <Asset/LightmapExport.hpp>
#include <Asset/Importer/Mesh.hpp>
#include <glm/gtc/packing.hpp>
#include <Core/JobSystem.hpp>
#include <Core/UUID.hpp>
#include <filesystem>
#include <stb_image.h>

static Asset::Mesh Cube()
{
    Asset::Mesh cube;
    for (int i = 0; i < 8; ++i)
    {
        float3 p(float(i & 1), float((i >> 1) & 1), float(i >> 2));
        cube.vertices.emplace_back(FVertex{p, normalize(p - .5f), float3(1, 0, 0), 1, float2(p)});
    }
    cube.indices = {0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4,
                    2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5};
    return cube;
}

static void CheckPositionPacking()
{
    // A thin strip near eye height. All three heights would round to the same FP16 value.
    FImportedMesh mesh(GLOBAL_ALLOC);
    for (float3 p : {float3(-.07f, 1.44995f, .05f), float3(.02f, 1.45001f, .05f), float3(.06f, 1.45014f, .05f)})
        mesh.vertices.push_back({p, {0, 0, 1}, {1, 0, 0}, 1, {.25f, .5f}});
    mesh.Quantize();
    auto frame = PositionFrame(mesh.positionBounds);
    CHECK(frame.Extent().z > 0);
    CHECK(mesh.verticesQuantized.front().position[0] == -32767);
    CHECK(mesh.verticesQuantized.back().position[0] == 32767);
    auto original = mesh.vertices;
    mesh.vertices.clear();
    CHECK(mesh.EnsureRaw());
    for (size_t i = 0; i < original.size(); ++i)
    {
        auto const& packed = mesh.verticesQuantized[i];
        CHECK(packed.position[2] == 0 && packed.position[3] == 0);
        CHECK(mesh.vertices[i].position.z == .05f && mesh.vertices[i].uv == original[i].uv);
        CHECK(length(mesh.vertices[i].position - original[i].position) < 1.1e-6f);
        if (i)
            CHECK(mesh.vertices[i].position.y > mesh.vertices[i - 1].position.y);
    }
    // Dynamic positions retain the input bits even outside the FP16 range.
    auto moving = original[1];
    moving.position.x = 70000.125f;
    auto dynamic = FDynamicVertex::Pack(moving);
    CHECK(dynamic.position == moving.position);
    CHECK(dynamic.tbn32 == mesh.verticesQuantized[1].tbn32);
    CHECK(dynamic.uv[0] == mesh.verticesQuantized[1].uv[0] && dynamic.uv[1] == mesh.verticesQuantized[1].uv[1]);
}

static void CheckLocalTopology()
{
    auto cube = Cube();
    String error;
    std::atomic<bool> cancelled{true};
    CHECK(!Asset::CookLightmapMesh(cube, error, &cancelled) && cube.vertices.size() == 8);
    CHECK(Asset::CookLightmapMesh(cube, error));
    CHECK(cube.vertices.size() > 8 && cube.vertices.size() == cube.lightmapUV.size());
    CHECK(cube.indices.size() == 36 && cube.lightmapCharts.size() == 12);
    auto cooked = Asset::CookRigidMesh(cube);
    CHECK(std::ranges::equal(cube.indices, cooked.lods.front().indices));
    CHECK(cooked.verticesQuantized.size() == cube.vertices.size() && cooked.uv1.size() == cube.vertices.size());
    for (size_t i = 0; i < cooked.uv1.size(); ++i)
    {
        CHECK(glm::unpackUnorm2x16(cooked.uv1[i]) == cube.lightmapUV[i]);
        CHECK(cooked.vertices[i].uv == float2(cooked.vertices[i].position));
    }
    // A second cook of the same layout as authored UV1 must not re-weld the chart seams.
    cube.lightmapCharts.clear();
    auto authored = Asset::CookRigidMesh(cube);
    CHECK(authored.uv1.size() == cooked.uv1.size());
    auto packed = SerializedFromMesh(authored);
    CHECK(packed.first.uv1.count == authored.uv1.size());
    CHECK(packed.first.uv1.decodedSize == authored.uv1.size() * sizeof(uint32_t));
}

static void CheckOverlapDiagnostic()
{
    Asset::FImportedScene scene;
    scene.nodes.resize(2);
    scene.nodes[1].name = "Projector";
    scene.instances = {{1, 0, -1, 0}};
    auto& mesh = scene.meshes.emplace_back(Cube());
    mesh.indices = {0, 2, 1, 4, 5, 6};
    for (auto const& v : mesh.vertices)
        mesh.lightmapUV.push_back(v.uv);
    mesh.lightmapCharts = {0, 1};

    FLightmap map{.size = 32};
    Vector<FLightmapSurface> surfaces(GLOBAL_ALLOC);
    String error;
    CHECK(!Asset::PrepareLightmap(scene, Asset::LightmapLayout::Unwrap, map, surfaces, error));
    CHECK(error.find("Projector") != String::npos && error.find("instance 0") != String::npos);
    CHECK(error.find("non-manifold") != String::npos && error.find("Contribute to baked GI") != String::npos);
    CHECK(error.find("--unwrap") == String::npos && error.find("--grid") == String::npos);

    mesh.lightmapCharts.clear();
    scene.nodes[1].name.clear();
    CHECK(!Asset::PrepareLightmap(scene, Asset::LightmapLayout::Auto, map, surfaces, error));
    CHECK(error.find("Overlapping UV1 on instance 0") != String::npos && error.find("--unwrap") != String::npos);
}

static void CheckMaterialUVs()
{
    Asset::FImportedScene scene;
    scene.nodes.resize(1);
    scene.instances = {{0, 0, -1, 0}};
    auto& mesh = scene.meshes.emplace_back();
    mesh.indices = {0, 1, 2};
    mesh.lightmapUV = {{0, 0}, {1, 0}, {0, 1}};
    for (auto p : mesh.lightmapUV)
        mesh.vertices.push_back({float3(p, 0), {0, 0, 1}, {1, 0, 0}, 1, {.125f, .25f}});
    auto image = ConstructShared<FTexture>(GLOBAL_ALLOC, GLOBAL_ALLOC);
    image->Initialize(RHIResourceFormat::R8G8B8A8Unorm, RHITextureDimension::E2D, 2, 2);
    image->bytes = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 0, 0, 0, 255};
    scene.textures.push_back({.image = image});
    auto& m = scene.materials.emplace_back();
    m.baseColorTexture = m.emissiveTexture = 0;
    m.baseColorFactor = float4(1);
    m.emissiveFactor = float3(.5f);
    // The same UV0 must land on blue for albedo and green for emission.
    m.baseColorUV = {.offset = {.5f, .5f}, .scale = {2, 1}, .rotation = radians(90.f)};
    m.emissiveUV.offset = {.625f, 0};

    FLightmap map{.size = 8, .samples = 1};
    String error;
    Vector<FLightmapSurface> surfaces(GLOBAL_ALLOC);
    CHECK(Asset::PrepareLightmap(scene, Asset::LightmapLayout::Auto, map, surfaces, error) && !surfaces.empty());
    map.texels.resize(map.size * map.size);
    float4 planes[] = {float4(1), float4(1), float4(1), float4(1)};
    for (auto& s : surfaces)
        CHECK(map.texels[s.pixel].Pack(planes));
    Vector<float4> pixels(GLOBAL_ALLOC);
    CHECK(Asset::ResolveLightmap(scene, map, Asset::LightmapOutput::Unlit, map.size, pixels, error));
    for (auto& s : surfaces)
        CHECK(length(pixels[s.pixel] - float4(0, .5f, 1, 1)) < 1e-5f);
    m.baseColorUV.rotation = 0;
    CHECK(!Asset::MatchesLightmap(scene, map));
}

static void CheckAssetContentID()
{
    uint8_t data[] = {1, 2, 3, 4};
    auto bytes = AssetBytes::FromOwned(Span<const uint8_t>(data));
    auto id = FUUID::FromBytes(data, sizeof(data));
    AssetArray<uint8_t> values;
    values.Borrow(bytes);
    CHECK(values.ContentID() == id && values.Backing());
    auto copy = values;
    copy[0] = 0;
    CHECK(!copy.Backing() && copy.ContentID() != id && values.ContentID() == id);
    copy.DecodeOnRead(bytes, bytes.size(), [](Span<const uint8_t> input, Span<uint8_t> output)
                      { std::reverse_copy(input.begin(), input.end(), output.begin()); });
    uint8_t decoded[] = {4, 3, 2, 1};
    auto reversed = FUUID::FromBytes(decoded, sizeof(decoded));
    CHECK(copy.ContentID() == reversed);
    values = std::move(copy);
    auto empty = FUUID::FromBytes(nullptr, 0);
    CHECK(values.ContentID() == reversed && copy.ContentID() == empty);
    values.clear();
    CHECK(values.ContentID() == empty);
    values.insert(nullptr, {1, 2, 3, 4});
    CHECK(values.ContentID() == id);
}

static void CheckParallelCook()
{
    auto cube = Cube(), face = Cube();
    face.indices.resize(6);
    Asset::Mesh const* sources[] = {&face, nullptr, &cube, &face};
    Asset::Mesh results[4];
    JobSystem workers({.workerCount = 2, .allocator = GLOBAL_ALLOC});
    auto const& vertices = cube.vertices;
    auto id = FUUID::FromBytes(vertices.data(), vertices.size() * sizeof(FVertex));
    for (int i = 0; i < 8; ++i)
        workers.CreateJob("Read mesh content ID", [&] { CHECK(vertices.ContentID() == id); });
    workers.Join();
    String error;
    std::atomic_bool cancelled{};
    auto pack = [&](size_t i, Asset::Mesh&& mesh)
    {
        CHECK(sources[i] && results[i].vertices.empty());
        auto packed = Asset::PackMesh(mesh);
        CHECK(packed.first.uv1.count == mesh.vertices.size());
        results[i] = std::move(mesh);
    };
    CHECK(Asset::CookLightmapBatch(sources, &workers, error, &cancelled, pack));
    CHECK(results[1].vertices.empty() && face.lightmapUV.empty() && cube.lightmapUV.empty());
    for (size_t i : {0, 2, 3})
    {
        auto reference = *sources[i];
        CHECK(Asset::CookLightmapMesh(reference, error));
        CHECK(reference.indices == results[i].indices && reference.lightmapUV == results[i].lightmapUV);
        CHECK(reference.lightmapCharts == results[i].lightmapCharts &&
              reference.lightmapAspect == results[i].lightmapAspect);
    }

    // A mix of repeated, unreferenced and cached meshes must keep the original slot IDs.
    Asset::FImportedScene scene;
    scene.nodes.resize(4);
    scene.meshes = {face, {}, cube, results[3]};
    scene.instances = {{0, 0, -1, 2}, {1, 0, -1, 0}, {2, 0, -1, 2}, {3, 0, -1, 3}};
    auto cached = scene.meshes[3].lightmapUV.data();
    CHECK(Asset::CookLightmapMeshes(scene, Asset::LightmapLayout::Unwrap, error));
    CHECK(scene.meshes[0].lightmapUV == results[0].lightmapUV && scene.meshes[1].lightmapUV.empty());
    CHECK(scene.meshes[2].lightmapUV == results[2].lightmapUV && scene.meshes[3].lightmapUV.data() == cached);

    // On the caller alone the largest mesh should run first. Cancelling it skips pending slots.
    JobSystem caller({.workerCount = 0, .allocator = GLOBAL_ALLOC});
    auto stop = [&](size_t i, Asset::Mesh&&)
    {
        CHECK(i == 2);
        cancelled = true;
    };
    CHECK(!Asset::CookLightmapBatch(sources, &caller, error, &cancelled, stop));
    CHECK(cancelled && error.empty());
    CHECK(!Asset::CookLightmapBatch(sources, &workers, error, &cancelled, pack));
    cancelled = false;

    // A failure reports the original mesh index even after sorting.
    cube.indices[0] = UINT32_MAX;
    CHECK(!Asset::CookLightmapBatch(sources, &workers, error, &cancelled, [](size_t, Asset::Mesh&&) {}));
    CHECK(error.starts_with("Mesh 2.") && !cancelled);
}

int main(int argc, char** argv)
{
    if (argc != 2)
        return 2;
    CheckPositionPacking();
    CheckLocalTopology();
    CheckOverlapDiagnostic();
    CheckMaterialUVs();
    CheckAssetContentID();
    CheckParallelCook();
    Asset::FImportedScene scene;
    scene.nodes.resize(2);
    scene.nodes[1].world[0][0] = -1;
    scene.instances = {{0, 0, -1, 0}, {1, 0, -1, 0}};
    auto& material = scene.materials.emplace_back();
    material.baseColorFactor = {.25f, .5f, .75f, 1};
    material.emissiveFactor = float3(0);
    material.metallicFactor = 0;
    auto& mesh = scene.meshes.emplace_back();
    mesh.vertices.resize(3);
    mesh.indices.resize(3);
    for (int i = 0; i < 3; ++i)
    {
        mesh.indices[i] = i;
        mesh.vertices[i] = {float3(i == 1, i == 2, 0), float3(0, 0, 1), float3(1, 0, 0), 1, float2(0)};
    }

    FLightmap map{.size = 64, .samples = 1};
    Vector<FLightmapSurface> surfaces(GLOBAL_ALLOC);
    Vector<uint32_t> charts(GLOBAL_ALLOC);
    String error;
    CHECK(Asset::PrepareLightmap(scene, Asset::LightmapLayout::Unwrap, map, surfaces, error, nullptr, &charts));
    CHECK(charts.size() == 64 * 64 && !surfaces.empty());
    CHECK(map.meshLocal && map.bindings.size() == 2);
    CHECK(map.bindings[0].primitive == map.bindings[1].primitive && map.bindings[0].offset != map.bindings[1].offset);
    auto* uv = mesh.lightmapUV.data();
    FLightmap resized{.size = 128, .samples = 1};
    Vector<FLightmapSurface> second(GLOBAL_ALLOC);
    CHECK(Asset::PrepareLightmap(scene, Asset::LightmapLayout::Auto, resized, second, error));
    CHECK(resized.meshLocal && resized.sourceHash == map.sourceHash && uv == mesh.lightmapUV.data());
    resized.size = 8;
    CHECK(!Asset::PrepareLightmap(scene, Asset::LightmapLayout::Unwrap, resized, second, error));
    error.clear();
    Set<uint32_t> distinct(GLOBAL_ALLOC);
    map.texels.resize(charts.size());
    float4 planes[] = {float4(1), float4(0, 0, 0, 1), float4(0, 0, .25f, 1), float4(0, 0, 0, 1)};
    for (auto& s : surfaces)
    {
        distinct.insert(charts[s.pixel]);
        CHECK(map.texels[s.pixel].Pack(planes));
    }
    CHECK(distinct.size() == 2 && !distinct.contains(0));
    Asset::PadLightmap(map, surfaces, charts);
    size_t covered = 0, padding = 0;
    for (size_t i = 0; i < charts.size(); ++i)
    {
        if (charts[i] & Asset::LightmapPadding)
        {
            CHECK(distinct.contains(charts[i] & ~Asset::LightmapPadding));
            ++padding;
        }
        else if (charts[i])
            ++covered;
        CHECK(bool(charts[i]) == bool(map.texels[i].dc));
    }
    CHECK(covered == surfaces.size() && padding && covered + padding < charts.size());

    using File = Asset::LightmapFile;
    char uuid[40];
    auto prefix = Format("{}/{}-", argv[1], FUUID::Generate().Format(uuid, sizeof(uuid)));
    auto write = [&](const char* name, File format)
    {
        auto path = prefix + name;
        CHECK(Asset::ExportLightmapFile(path.c_str(), format, scene, map, map.size, 1, error));
        return path;
    };
    auto png = write("Unlit.png", File::UnlitPNG);
    auto glb = write("Unlit.glb", File::UnlitGLB);
    auto native = write("Lighting.flm", File::Native);
    FLightmap loaded;
    CHECK(LoadLightmap(native.c_str(), loaded) && Asset::MatchesLightmap(scene, loaded));
    CHECK(loaded.meshLocal && loaded.bindings == map.bindings);
    auto original = std::as_const(mesh).lightmapUV[0];
    mesh.lightmapUV[0].x += .25f;
    CHECK(!Asset::MatchesLightmap(scene, loaded));
    mesh.lightmapUV[0] = original;
    CHECK(Asset::MatchesLightmap(scene, loaded));
    loaded.texels[0].bands[0][0] = 0x7c00;
    CHECK(loaded.ValidLayout() && !loaded.Valid());
    loaded.bindings[0].scale.x = 0;
    CHECK(!loaded.ValidLayout());
    {
        auto texture = AssetBytes::Open(png.c_str());
        auto model = AssetBytes::Open(glb.c_str());
        CHECK(texture && model);
        auto bytes = model.Bytes(), image = texture.Bytes();
        CHECK(std::search(bytes.begin(), bytes.end(), image.begin(), image.end()) != bytes.end());
        int width, height;
        auto* rgba = stbi_load_from_memory(image.data(), int(image.size()), &width, &height, nullptr, 4);
        CHECK(rgba && width == 64 && height == 64);
        uint8_t expected[4];
        Asset::LightmapRGBA(material.baseColorFactor, 2, expected);
        for (size_t i = 0; i < charts.size(); ++i)
            if (charts[i])
                CHECK(!std::memcmp(rgba + 4 * i, expected, 4));
        stbi_image_free(rgba);
    }

    // A failed export must preserve the last saved asset.
    map.indirectOnly = true;
    CHECK(!Asset::ExportLightmapFile(glb.c_str(), File::UnlitGLB, scene, map, map.size, 0, error));
    CHECK(AssetBytes::Open(glb.c_str()));
    for (auto* path : {&png, &glb, &native})
        std::filesystem::remove(std::filesystem::u8path(path->c_str()));
    return 0;
}
