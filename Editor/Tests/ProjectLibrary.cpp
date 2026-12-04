#include "../ProjectLibrary.hpp"
#include <Asset/Importer/Texture.hpp>
#include <SDL3/SDL_main.h>
#include <fstream>

namespace fs = std::filesystem;
using namespace Editor;

int main(int argc, char** argv)
{
    if (argc != 2)
        return 1;
    char uuid[40];
    auto root = fs::absolute(argv[1]) / FUUID::Generate().Format(uuid, sizeof(uuid));
    CHECK(fs::create_directory(root));
    auto source = root / "original";
    fs::create_directory(source);
    auto doc = ProjectLibrary::Text(root / "Scene.fndoc");
    auto model = ProjectLibrary::Text(source / "model.gltf");
    constexpr float points[] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    std::ofstream(source / "triangle.bin", std::ios::binary)
        .write(reinterpret_cast<char const*>(points), sizeof(points));
    std::string json = R"({"asset":{"version":"2.0"},"buffers":[{"uri":"triangle.bin","byteLength":36}],
"bufferViews":[{"buffer":0,"byteLength":36}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]}],
"images":[{"uri":"color.png"}],"textures":[{"source":0}],"materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0}}}],
"meshes":[{"primitives":[{"attributes":{"POSITION":0},"material":0}]}],"nodes":[{"mesh":0}],
"scenes":[{"nodes":[0],"extensions":{"EXT_foundation_environment":{"type":"hdri","uri":"light.hdr"}}}],"scene":0})";
    std::ofstream(source / "model.gltf") << json;
    float environment[] = {1.f, .5f, .25f, 1.f};
    SaveHDR(environment, 1, 1, ProjectLibrary::Text(source / "light.hdr"));
    std::vector<unsigned char> pixels(128 * 128 * 4, 255);
    SavePNG(pixels.data(), 128, 128, ProjectLibrary::Text(source / "color.png"));
    String error;
    auto library = ProjectLibrary::Open(doc.c_str(), "Art", true, error);
    CHECK(library);
    CHECK(!ProjectLibrary::Open(doc.c_str(), "../escape", true, error));
    error.clear();
    ProjectAsset entry;
    CHECK_MSG(library->Import(model.c_str(), entry, error), "{}", error);
    CHECK(library->Entries()->size() == 3);
    std::atomic_bool cancel{};
    SceneData scene;
    CHECK_MSG(library->Model(entry, scene, nullptr, cancel, error), "{}", error);
    CHECK(scene.meshes.size() == 1 && scene.textures.size() == 1);
    CHECK(scene.environmentMap && !scene.environmentAsset.empty());
    auto asset = *library->Find(scene.textures[0].assetID);
    auto oldRevision = scene.textures[0].sourceRevision;
    auto geometry = library->Geometry(*scene.meshes[0].source, {.rigid = true});
    CHECK(!geometry.empty());
    auto tex = library->Texture(scene.textures[0].image, true, nullptr);
    CHECK(tex->GetNumMips() == 8 && tex->GetFormat() == RHIResourceFormat::Bc7Srgb);
    scene.materials[1].roughnessFactor = .37f;
    scene.components.push_back(
        {.owner = scene.nodes[0].documentID,
         .type = "test.material",
         .fields = {{.name = "mesh", .type = ScriptFieldType::Mesh, .target = scene.meshes[0].documentID}}});
    DocumentHistory history;
    history.Reset(scene);
    CHECK(SaveDocumentFile(doc.c_str(), history.Current(), error, "Art"));
    CHECK(fs::file_size(fs::u8path(doc.c_str())) < pixels.size());
    auto sourceImage = fs::u8path(library->Source(asset).c_str());
    auto moved = sourceImage.parent_path() / "renamed.png";
    fs::rename(sourceImage, moved);
    fs::rename(sourceImage.string() + ".meta", moved.string() + ".meta");
    fs::copy_file(source / "color.png", sourceImage);
    pixels[0] = 42;
    SavePNG(pixels.data(), 128, 128, ProjectLibrary::Text(moved));
    CHECK(library->Scan(error));
    CHECK(library->Find(asset.id)->path.ends_with("renamed.png"));
    auto output = root / "Library";
    fs::rename(output, root / "Previous cache");
    SceneData recovered;
    CHECK_MSG(LoadProjectDocument(doc.c_str(), recovered, error, library, nullptr, cancel), "{}", error);
    CHECK(recovered.assetFolder == "Art" && recovered.textures[0].sourceRevision != oldRevision);
    CHECK(recovered.environmentMap && recovered.environmentAsset == scene.environmentAsset);
    CHECK(recovered.textures[0].image->bytes[0] == 42 && recovered.textures[0].assetID == asset.id);
    CHECK(recovered.materials[1].roughnessFactor == .37f &&
          recovered.components[0].fields[0].target == recovered.meshes[0].documentID);
    CHECK(library->Geometry(*recovered.meshes[0].source, {.rigid = true}) == geometry);
    history.Reset(recovered);
    auto cooked = ProjectLibrary::Text(root / "standalone.fscn");
    CHECK_MSG(CookDesktopScene(cooked.c_str(), history.Current(), error, library.get()), "{}", error);
    // Store the same texture inside a GLB BIN chunk, retaining the external triangle buffer.
    std::ifstream png(moved, std::ios::binary);
    std::string bin{std::istreambuf_iterator<char>(png), {}};
    png.close();
    auto count = std::to_string(bin.size());
    auto replace = [&](std::string_view field, std::string const& value)
    {
        auto at = json.find(field);
        CHECK(at != std::string::npos);
        json.replace(at, field.size(), value);
    };
    replace("\"buffer\":0", "\"buffer\":1");
    replace("\"buffers\":[", "\"buffers\":[{\"byteLength\":" + count + "},");
    replace("],\"accessors\"", ",{\"buffer\":0,\"byteLength\":" + count + "}],\"accessors\"");
    replace("\"uri\":\"color.png\"", "\"bufferView\":1,\"mimeType\":\"image/png\"");
    json.resize((json.size() + 3) & ~size_t(3), ' ');
    bin.resize((bin.size() + 3) & ~size_t(3));
    auto glbPath = source / "packed.glb";
    {
        std::ofstream glb(glbPath, std::ios::binary);
        auto word = [&](uint32_t value) { glb.write(reinterpret_cast<char const*>(&value), sizeof(value)); };
        word(0x46546c67);
        word(2);
        word(uint32_t(28 + json.size() + bin.size()));
        word(uint32_t(json.size()));
        word(0x4e4f534a);
        glb << json;
        word(uint32_t(bin.size()));
        word(0x004e4942);
        glb << bin;
    }
    CHECK_MSG(library->Import(ProjectLibrary::Text(glbPath).c_str(), entry, error), "{}", error);
    SceneData packed;
    CHECK_MSG(library->Model(entry, packed, nullptr, cancel, error), "{}", error);
    CHECK(packed.textures.size() == 1 && packed.textures[0].assetID == entry.id && !packed.textures[0].part.empty());
    DocumentHistory packedHistory;
    packedHistory.Reset(packed);
    auto packedDoc = ProjectLibrary::Text(root / "Packed.fndoc");
    CHECK(SaveDocumentFile(packedDoc.c_str(), packedHistory.Current(), error, "Art"));
    CHECK(fs::file_size(fs::u8path(packedDoc.c_str())) < pixels.size());
    SceneData reopened;
    CHECK_MSG(LoadDocumentFile(packedDoc.c_str(), reopened, error), "{}", error);
    CHECK(reopened.textures[0].part == packed.textures[0].part && reopened.textures[0].image->bytes[0] == 42);
    CHECK_MSG(library->CookAssets(error), "{}", error);
    for (auto extension : {".mesh", ".bc7", ".lighting"})
        CHECK(std::ranges::any_of(fs::directory_iterator(output / "PCVK-v1"),
                                  [&](auto& file) { return file.path().extension() == extension; }));
    fs::rename(root / "Art", root / "Hidden sources");
    SceneData player;
    CHECK(LoadCookedScene(cooked.c_str(), player, error) && player.meshes[0].assetID.empty() &&
          player.textures[0].image->GetFormat() == RHIResourceFormat::Bc7Srgb);
    CHECK(!LoadDocumentFile(doc.c_str(), recovered, error));
    fs::remove_all(root);
    return 0;
}
