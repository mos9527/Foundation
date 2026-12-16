#include <Asset/LightmapExport.hpp>
#include <Asset/Importer/Mesh.hpp>
#include <glm/gtc/packing.hpp>
#include <Core/UUID.hpp>
#include <filesystem>
#include <set>
#include <stb_image.h>

static void CheckLocalTopology()
{
    Asset::Mesh cube;
    for (int i = 0; i < 8; ++i)
    {
        float3 p(float(i & 1), float((i >> 1) & 1), float(i >> 2));
        cube.vertices.emplace_back(FVertex{p, normalize(p - .5f), float3(1, 0, 0), 1, float2(p)});
    }
    cube.indices = {0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4,
                    2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5};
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

int main(int argc, char** argv)
{
    if (argc != 2)
        return 2;
    CheckLocalTopology();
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
    CHECK(map.meshLocal && map.cornerUV.empty() && map.bindings.size() == 2);
    CHECK(map.bindings[0].primitive == map.bindings[1].primitive && map.bindings[0].offset != map.bindings[1].offset);
    auto* uv = mesh.lightmapUV.data();
    FLightmap resized{.size = 128, .samples = 1};
    Vector<FLightmapSurface> second(GLOBAL_ALLOC);
    CHECK(Asset::PrepareLightmap(scene, Asset::LightmapLayout::Auto, resized, second, error));
    CHECK(resized.meshLocal && resized.sourceHash == map.sourceHash && uv == mesh.lightmapUV.data());
    resized.size = 8;
    CHECK(!Asset::PrepareLightmap(scene, Asset::LightmapLayout::Unwrap, resized, second, error));
    error.clear();
    std::set<uint32_t> distinct;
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
    CHECK(loaded.meshLocal && loaded.cornerUV.empty() && loaded.bindings == map.bindings);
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
