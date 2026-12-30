#include "../ProjectLibrary.hpp"
#include <Asset/Importer/Texture.hpp>
#include <Asset/Importer/Gltf.hpp>
#include <Resource/SceneFlags.h>
#include <Math/Quantize.hpp>
#include <SDL3/SDL_main.h>
#include <SDL3/SDL_process.h>
#include <bc7decomp.h>
#include <fstream>

namespace fs = std::filesystem;
using namespace Editor;

static void CheckEnvironmentFormat(ProjectLibrary& library, JobSystem& jobs)
{
    FTexture image(GLOBAL_ALLOC);
    image.Initialize(RHIResourceFormat::R32G32B32A32SignedFloat, RHITextureDimension::E2D, 8, 4);
    image.bytes.resize(image.GetSize());
    std::fill_n(reinterpret_cast<float4*>(image.bytes.data()), 32, float4(115200.f, 32768.f, 256.f, 1.f));
    for (int pass = 0; pass < 2; ++pass)
    {
        String error;
        FEnvironmentLighting lighting;
        CHECK_MSG(library.Environment(image, lighting, &jobs, &error), "{}", error);
        CHECK(lighting.averageRadiance > 110000.f);
        auto const& pano = lighting.panorama;
        CHECK(pano.GetFormat() == RHIResourceFormat::E5B9G9R9Ufloat &&
              pano.GetViewDimension() == RHITextureDimension::E2D && pano.GetNumMips() == 1 &&
              pano.GetSize() == 32 * sizeof(uint32_t));
        auto const& map = lighting.specular;
        CHECK(map.GetFormat() == RHIResourceFormat::E5B9G9R9Ufloat &&
              map.GetViewDimension() == RHITextureDimension::ECube && map.GetNumLayers() == 6 &&
              map.GetWidth() == 4 && map.GetHeight() == 4 && map.GetNumMips() == 3);
        CHECK(map.GetSize() == 6 * (16 + 4 + 1) * sizeof(uint32_t));
        // The scaled texel fits at exponent 31 without clipping the brightest channel.
        CHECK(lighting.radianceScale == 2.f);
        constexpr uint32_t expectedWord = (31u << 27) | (1u << 18) | (128u << 9) | 450u;
        uint32_t panoPixel;
        std::memcpy(&panoPixel, pano.GetSubresource(0, 0).data(), sizeof(panoPixel));
        CHECK(panoPixel == expectedWord);
        for (uint32_t face = 0; face < 6; ++face)
            for (uint32_t mip = 0; mip < map.GetNumMips(); ++mip)
            {
                uint32_t pixel;
                std::memcpy(&pixel, map.GetSubresource(mip, face).data(), sizeof(pixel));
                CHECK(pixel == expectedWord);
            }
    }
}

static void CheckEnvironmentSplit(ProjectLibrary& library, JobSystem& jobs)
{
    // A small disk straddling the longitude seam. The CDF must always describe the full source.
    constexpr uint32_t w = 128, h = 64, row = 21;
    FTexture image(GLOBAL_ALLOC);
    image.Initialize(RHIResourceFormat::R32G32B32A32SignedFloat, RHITextureDimension::E2D, w, h);
    image.bytes.resize(image.GetSize());
    auto* pixels = reinterpret_cast<float4*>(image.bytes.data());
    std::fill_n(pixels, w * h, float4(1));
    pixels[row * w] = pixels[row * w + w - 1] = float4(102400.f, 51200.f, 25600.f, 1);
    auto original = image.bytes.ContentID();
    String error;
    FEnvironmentLighting pt;
    FEnvironmentSunSettings automatic{EnvironmentSunMode::Auto};
    CHECK_MSG(library.Environment(image, pt, &jobs, &error, automatic, {true, false}), "{}", error);
    CHECK(pt.marginal.IsValid() && pt.conditional.IsValid() && !pt.specular.IsValid() && !pt.sky.IsValid());
    auto pixel = [](FTexture const& tex, uint32_t i)
    {
        uint32_t word;
        std::memcpy(&word, tex.GetSubresource(0, 0).data() + i * sizeof(word), sizeof(word));
        return dequantizeRGB9E5(word);
    };
    CHECK(pixel(pt.panorama, row * w) * pt.radianceScale == float3(pixels[row * w]));
    FEnvironmentLighting raster;
    CHECK_MSG(library.Environment(image, raster, &jobs, &error, automatic, {false, true}), "{}", error);
    CHECK(!raster.marginal.IsValid() && !raster.conditional.IsValid() && raster.specular.IsValid());
    CHECK(raster.sky.IsValid() && raster.sun.diameter > 0 && raster.sun.fraction > .9f);
    CHECK(raster.sun.direction.x > .8f && raster.sun.direction.y < 0 && std::abs(raster.sun.direction.z) < 1e-4f);
    CHECK(raster.averageRadiance == pt.averageRadiance && raster.skyAverageRadiance < 2.f);
    FEnvironmentLighting manual;
    CHECK_MSG(library.Environment(image, manual, &jobs, &error, {EnvironmentSunMode::Manual, 8.f}), "{}", error);
    CHECK(pixel(manual.sky, row * w) * manual.radianceScale == float3(8, 4, 2));
    CHECK(manual.panorama.bytes == pt.panorama.bytes && manual.marginal.bytes == pt.marginal.bytes &&
          manual.conditional.bytes == pt.conditional.bytes);
    float area = (4.f * pi<float>() / w) * (std::cos(pi<float>() * row / h) - std::cos(pi<float>() * (row + 1) / h));
    CHECK(std::abs(manual.sun.irradiance.x / ((102400.f - 8.f) * area) - 1.f) < 1e-4f);
    CHECK(image.bytes.ContentID() == original);
    FEnvironmentLighting off;
    CHECK_MSG(library.Environment(image, off, &jobs, &error), "{}", error);
    CHECK(!off.sky.IsValid() && off.sun.diameter == 0 && off.sh[0].x > raster.sh[0].x);
    // A second, separate peak must not be merged into a fictitious directional light.
    reinterpret_cast<float4*>(image.bytes.data())[row * w + w / 2] = pixels[row * w];
    FEnvironmentLighting multiple;
    PrepareEnvironmentMap(image, multiple, &jobs, GLOBAL_ALLOC, automatic, {false, true});
    CHECK(!multiple.sky.IsValid() && multiple.sun.diameter == 0);
}

static void CheckProjectStartup(fs::path const& root)
{
    String error, document;
    auto folder = root / "Projects" / "New Project";
    auto missing = ProjectLibrary::Text(folder / "Missing.fndoc");
    CHECK(ResolveProject(missing.c_str(), document, error) == ProjectChoice::Failed);
    CHECK(!fs::exists(folder.parent_path()));
    auto directory = ProjectLibrary::Text(folder);
    CHECK_MSG(ResolveProject(directory.c_str(), document, error) == ProjectChoice::Ready, "{}", error);
    CHECK(fs::equivalent(fs::u8path(document.c_str()), folder / "New Project.fndoc"));
    SceneData scene;
    SharedPtr<ProjectLibrary> library;
    std::atomic_bool cancel{};
    CHECK_MSG(LoadEditorProject(document.c_str(), scene, error, library, nullptr, cancel), "{}", error);
    CHECK(library && scene.assetFolder == "Assets" && scene.nodes.empty());
    CHECK(fs::is_directory(folder / "Assets") && fs::is_directory(folder / "Library"));
    auto first = document;
    fs::rename(folder / "New Project.fndoc", folder / "Existing.fndoc");
    CHECK(ResolveProject(directory.c_str(), document, error) == ProjectChoice::Ready);
    CHECK(document.ends_with("Existing.fndoc") && !fs::exists(fs::u8path(first.c_str())));
    std::ofstream(folder / "Other.fndoc") << "broken";
    CHECK(ResolveProject(directory.c_str(), document, error) == ProjectChoice::ChooseDocument);
    CHECK(document.empty() && !fs::exists(fs::u8path(first.c_str())));
    auto choice = ProjectLibrary::Text(folder / "Existing.fndoc");
    CHECK(ResolveProject(choice.c_str(), document, error) == ProjectChoice::Ready);
    CHECK_MSG(LoadEditorProject(document.c_str(), scene, error, library, nullptr, cancel), "{}", error);
    CHECK(ResolveProject(first.c_str(), document, error) == ProjectChoice::Failed);
    CHECK(!fs::exists(fs::u8path(first.c_str())));
    auto custom = ProjectLibrary::Text(folder / "Custom.fndoc");
    std::ofstream(folder / "Custom.fndoc") << R"({"format":"Foundation Scene","version":1,"assetFolder":"Source Art"})";
    CHECK_MSG(LoadEditorProject(custom.c_str(), scene, error, library, nullptr, cancel), "{}", error);
    CHECK(library && scene.assetFolder == "Source Art" && fs::is_directory(folder / "Source Art"));
    auto loose = root / "Loose";
    CHECK(fs::create_directory(loose));
    auto portable = ProjectLibrary::Text(loose / "Portable.fndoc");
    std::ofstream(loose / "Portable.fndoc") << R"({"format":"Foundation Scene","version":1})";
    auto before = fs::file_size(loose / "Portable.fndoc");
    CHECK_MSG(LoadEditorProject(portable.c_str(), scene, error, library, nullptr, cancel), "{}", error);
    CHECK(library && scene.assetFolder == "Assets" && fs::is_directory(loose / "Library"));
    CHECK(fs::file_size(loose / "Portable.fndoc") == before);
    DocumentHistory history;
    history.Reset(scene);
    CHECK(SaveDocumentFile(portable.c_str(), history.Current(), error, scene.assetFolder));
    CHECK(OpenBatchProject(portable.c_str(), error));
}

static void CheckSkin(ProjectLibrary& library, fs::path const& folder)
{
    auto path = folder / "Rig.gltf";
    constexpr float positions[] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    constexpr uint8_t joints[12]{};
    constexpr float weights[] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    std::ofstream(folder / "rig.bin", std::ios::binary)
        .write(reinterpret_cast<char const*>(positions), sizeof(positions))
        .write(reinterpret_cast<char const*>(joints), sizeof(joints))
        .write(reinterpret_cast<char const*>(weights), sizeof(weights));
    std::ofstream(path) << R"({"asset":{"version":"2.0"},"buffers":[{"uri":"rig.bin","byteLength":96}],
"bufferViews":[{"buffer":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":12},{"buffer":0,"byteOffset":48,"byteLength":48}],
"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},
{"bufferView":1,"componentType":5121,"count":3,"type":"VEC4"},{"bufferView":2,"componentType":5126,"count":3,"type":"VEC4"}],
"meshes":[{"primitives":[{"attributes":{"POSITION":0,"JOINTS_0":1,"WEIGHTS_0":2}}]},{"primitives":[{"attributes":{"POSITION":0}}]}],
"nodes":[{"name":"Root","children":[1,2,3]},{"name":"Joint"},{"name":"Body","mesh":0,"skin":0},{"name":"Prop","mesh":1}],
"skins":[{"name":"Armature","joints":[1]}],"scenes":[{"nodes":[0]}],"scene":0})";
    String error;
    CHECK_MSG(library.Scan(error), "{}", error);
    auto asset = library.At(path);
    CHECK(asset && asset->catalog && asset->catalog->At(PartType::Skin, 0));
    auto id = asset->catalog->At(PartType::Mesh, 0)->id;
    std::ofstream(path, std::ios::app) << " ";
    std::atomic_bool cancel{};
    SceneData model;
    CHECK_MSG(library.Model(*asset, model, nullptr, cancel, error, true, &id), "{}", error);
    CHECK(model.nodes.size() == 3 && model.meshes.size() == 1 && model.skins.size() == 1);
    CHECK(model.nodes[model.skins.front().joints.front()].name == "Joint");
    CHECK(model.meshes[0].skin == 0 && model.nodes[model.meshes[0].node].name == "Body");
    CHECK(model.components.size() == 1 && model.components[0].type == "Armature");
    CHECK(model.components[0].owner == model.nodes[model.meshes[0].node].documentID);
    CHECK(model.components[0].fields.front().target == model.nodes[model.skins[0].joints.front()].documentID);
    model.Evaluate(0, -1);
    CHECK(model.meshes[0].PackDeformed(model.skins, model.nodes));
    CHECK(model.PlaceAt({2, 3, 4}) == model.order.front());
    model.Evaluate(0, -1);
    auto const& mesh = model.meshes.front();
    auto bounds = mesh.Bounds(model.nodes[mesh.node].world);
    CHECK(bounds.min == float3(1.5f, 3, 4) && bounds.max == float3(2.5f, 4, 4));
}

static void CheckCatalog(ProjectLibrary& library, fs::path const& folder)
{
    auto path = folder / "Scenes.gltf";
    auto write = [&](bool reordered)
    {
        String first = R"({"attributes":{"POSITION":0},"material":0})";
        String second = R"({"attributes":{"POSITION":0},"material":1})";
        if (reordered)
            std::swap(first, second);
        std::ofstream file(path);
        file
            << R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":36,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAA"}],
"bufferViews":[{"buffer":0,"byteLength":36}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},
{"bufferView":0,"byteOffset":8,"componentType":5126,"count":2,"type":"SCALAR","min":[0],"max":[1]},
{"bufferView":0,"componentType":5126,"count":2,"type":"VEC3"}],
"animations":[{"name":"Move","samplers":[{"input":1,"output":2}],"channels":[{"sampler":0,"target":{"node":0,"path":"translation"}}]},
{"name":"Move","samplers":[{"input":1,"output":2}],"channels":[{"sampler":0,"target":{"node":1,"path":"translation"}}]}],
"materials":[{"name":"Red"},{"name":"Blue"}],"meshes":[{"name":")"
            << (reordered ? "Renamed" : "Body") << R"(","extras":{"foundation_id":"original-mesh"},"primitives":[)"
            << first << ',' << second << R"(]},{"name":"Loose","primitives":[{"attributes":{"POSITION":0}}]}],
"nodes":[{"name":"A","mesh":0},{"name":"B","mesh":0,"translation":[3,0,0]}],
"scenes":[{"name":"Left","nodes":[0]},{"name":"Right","nodes":[1]}],"scene":1})";
    };
    write(false);
    String error;
    CHECK_MSG(library.Scan(error), "{}", error);
    auto source = library.At(path);
    CHECK(source && source->catalog);
    auto id = [&](char const* name)
    {
        for (auto const& part : source->catalog->parts)
            if (part.name == name)
                return part.id;
        return String{};
    };
    auto left = id("Left"), body = id("Body"), red = id("Red");
    CHECK(!left.empty() && !body.empty() && !red.empty());
    auto duplicate = id("Move [1]");
    CHECK(!duplicate.empty() && duplicate != id("Move [2]"));
    CHECK(source->catalog->Find(duplicate)->detail.find("1.000 s") != String::npos);
    std::atomic_bool cancel{};
    auto load = [&](String const& selection)
    {
        SceneData data;
        CHECK_MSG(library.Model(*source, data, nullptr, cancel, error, false, &selection), "{}", error);
        return data;
    };
    auto active = load({});
    CHECK(active.nodes.size() == 1 && active.nodes[0].name == "B" && active.instances.size() == 2);
    CHECK(active.nodes[0].rest.position.x == 3 && active.materials.size() == 2);
    CHECK(active.clips.size() == 1 && active.clips[0].channels[0].node == 0);
    auto loose = load(id("Loose"));
    CHECK(loose.instances.size() == 1 && loose.nodes.size() == 1 && loose.clips.empty());
    auto alternate = load(left);
    CHECK(alternate.nodes.size() == 1 && alternate.nodes[0].name == "A");
    auto standalone = load(body);
    CHECK(standalone.nodes.size() == 1 && standalone.nodes[0].name == "Body");
    CHECK(standalone.meshes.size() == 2 && standalone.meshes[0].part.starts_with(body));
    auto firstSlot = standalone.meshes[0].part;
    DocumentHistory history;
    history.Reset(active);
    auto again = load({});
    history.RemapForAppend(again);
    CHECK(active.Append(std::move(again)));
    CHECK(active.nodes.size() == 2 && active.nodes[0].documentID != active.nodes[1].documentID);
    CHECK(active.clips[1].channels.front().node == 1);
    CHECK(history.Commit(active, "Place scene", allFields));
    auto material = load(red);
    CHECK(material.nodes.empty() && material.materials.size() == 1);
    CHECK(!ProjectLibrary::AssignMaterial(active, 0, material, history));
    CHECK(ProjectLibrary::AssignMaterial(active, active.instances[1].documentID, material, history));
    CHECK(history.Commit(active, "Assign copy", allFields));
    CHECK(active.instances[1].material == 4 && active.instances[3].material == 3);
    SceneData undone, redone;
    CHECK(DecodeDocument(history.Destination(false), undone) && undone.instances[1].material == 1);
    history.Accept(false);
    CHECK(DecodeDocument(history.Destination(true), redone) && redone.instances[1].material == 4);
    history.Accept(true);
    auto document = ProjectLibrary::Text(folder.parent_path() / "Placed.fndoc");
    CHECK_MSG(SaveDocumentFile(document.c_str(), history.Current(), error, "Art"), "{}", error);
    write(true);
    auto updated = load(body);
    CHECK(updated.meshes[1].part == firstSlot && updated.nodes[0].name == "Renamed");
    CHECK_MSG(library.Scan(error), "{}", error);
    source = library.At(path);
    CHECK(source && source->catalog && id("Red") == red && id("Renamed") == body);
    CHECK(id("Move [1]") != duplicate && !source->catalog->Find(duplicate));
    SceneData restored;
    CHECK_MSG(LoadDocumentFile(document.c_str(), restored, error), "{}", error);
    CHECK(restored.meshes[0].part == firstSlot && restored.materialNames[restored.instances[1].material] == "Red");
    auto previous = source->catalog;
    std::ofstream(path) << "{";
    SceneData invalid;
    CHECK(!library.Model(*source, invalid, nullptr, cancel, error, true));
    CHECK(library.Find(source->id)->catalog == previous);
    write(true);
}

static void CheckClipBindings(ProjectLibrary& library, fs::path const& root, char const* cooker)
{
    auto folder = root / "Art";
    auto path = folder / "Takes.gltf";
    auto write = [&](int revision)
    {
        float keys[]{0, revision == 1 ? 1.f : 2.f, 0, 0, 0, revision ? 8.f : 4.f, 0, 0};
        std::ofstream(folder / "keys.bin", std::ios::binary).write(reinterpret_cast<char const*>(keys), sizeof(keys));
        auto take = [](String name)
        {
            return R"({"name":")" + name + R"(","samplers":[{"input":0,"output":1}],"channels":[
{"sampler":0,"target":{"node":1,"path":"translation"}},{"sampler":0,"target":{"node":2,"path":"translation"}}]})";
        };
        auto walk = take("Walk"), jump = take("Jump");
        std::ofstream(path) << R"({"asset":{"version":"2.0"},"buffers":[{"uri":"keys.bin","byteLength":32}],
"bufferViews":[{"buffer":0,"byteLength":8},{"buffer":0,"byteOffset":8,"byteLength":24}],
"accessors":[{"bufferView":0,"componentType":5126,"count":2,"type":"SCALAR","min":[0],"max":[)"
                            << keys[1] << R"(]},
{"bufferView":1,"componentType":5126,"count":2,"type":"VEC3"}],
"nodes":[{"name":"Root","children":[1,2]},{"name":"Joint"},{"name":"Prop"}],
"extensions":{"EXT_foundation_animation":{"tracks":[{"name":"Authored","strips":[{"animation":0,"stripEnd":1}]}]}},
"animations":[)"
                            << (revision == 0       ? walk + "," + jump
                                    : revision == 2 ? jump
                                                    : jump + "," + walk)
                            << "]}";
    };
    write(0);
    String error, selection;
    std::atomic_bool cancel{};
    CHECK_MSG(library.Scan(error), "{}", error);
    auto asset = *library.At(path);
    auto walk = asset.catalog->At(PartType::Clip, 0);
    CHECK(walk && walk->detail.find("Root / Joint") != String::npos && walk->detail.find("2.000 s") != String::npos);
    auto model = [&](ProjectAsset const& source, bool place = false)
    {
        SceneData data;
        CHECK_MSG(library.Model(source, data, nullptr, cancel, error, true, place ? &selection : nullptr), "{}", error);
        return data;
    };
    auto authored = model(asset, true);
    DocumentHistory history;
    history.Reset(authored);
    auto copy = model(asset, true);
    history.RemapForAppend(copy);
    CHECK(authored.Append(std::move(copy)));
    CHECK(authored.tracks.size() == 2 && authored.tracks[1].strips[0].clip == 2);
    CHECK(authored.clips[2].targetRoot == authored.nodes[3].documentID);
    CHECK(authored.clips[2].channels[0].keys == authored.clips[0].channels[0].keys);
    auto rig = *library.At(folder / "Rig.gltf");
    auto scene = model(rig, true);
    history.Reset(scene);
    auto other = model(rig, true);
    history.RemapForAppend(other);
    CHECK(scene.Append(std::move(other)));
    auto a = scene.nodes[0].documentID, b = scene.nodes[4].documentID;
    CHECK(scene.components.size() == 2 && scene.components[0].type == "Armature" &&
          scene.components[1].type == "Armature");
    CHECK(scene.components[1].fields.front().target == scene.nodes[5].documentID);
    CHECK(scene.skins[scene.meshes[0].skin].root == 1);
    CHECK_MSG(scene.BindArmature(scene.components[0], scene.nodes[5].documentID, error), "{}", error);
    scene.ResolveArmatures();
    CHECK(scene.meshes.front().boundJoints == Vector<int>({5}, GLOBAL_ALLOC));
    CHECK(scene.BindArmature(scene.components[0], scene.nodes[1].documentID, error));
    scene.ResolveArmatures();
    auto takes = model(asset);
    CHECK(takes.meshes.empty());
    auto bind = [&](uint64_t target) { return ProjectLibrary::BindClip(scene, takes, walk->id, target, 0, error); };
    scene.nodes[0].name = "Character A";
    scene.nodes[4].name = "Character B";
    auto& prop = scene.nodes[3];
    CHECK(prop.sourceName == "Prop");
    prop.sourceName = "Other";
    CHECK(!bind(a) && error.find("Missing") != String::npos && scene.clips.empty());
    prop.sourceName = "Prop";
    scene.nodes[2].sourceName = "Joint";
    CHECK(!bind(a) && error.find("Ambiguous") != String::npos && scene.clips.empty());
    scene.nodes[2].sourceName = "Body";
    takes.nodes[1].joint = true;
    scene.nodes[1].joint = false;
    CHECK(!bind(a) && error.find("Incompatible joint") != String::npos && scene.clips.empty());
    scene.nodes[1].joint = true;
    takes.nodes[1].joint = false;
    {
        DocumentHistory drops;
        drops.Reset(scene);
        SceneData target;
        CHECK(DecodeDocument(drops.Current(), target));
        const size_t firstPlayer = target.components.size();
        auto& player = target.components.emplace_back();
        player.type = "Timeline";
        player.owner = a;
        player.timeline.sequence = drops.AllocateID();
        player.timeline.bindOwner = true;
        auto& lane = target.tracks.emplace_back();
        lane.sequence = player.timeline.sequence;
        target.components.push_back({.owner = a, .type = "Timeline"});
        target.components[firstPlayer].owner = b;
        target.components[firstPlayer + 1].timeline.sequence = lane.sequence;
        drops.Reset(target);
        ClipDrop drop{target.components[firstPlayer].documentID, lane.documentID, b, .75f};
        CHECK_MSG(ProjectLibrary::DropClip(target, takes, walk->id, drop, drops, error), "{}", error);
        CHECK(target.clips.size() == 1 && lane.strips[0].start == .75f && lane.strips[0].end == 2.75f);
        CHECK(target.AnimatorFor(1) == -1 && target.AnimatorFor(5) == 4);
        CHECK(target.components[1].armatureAnimator == 4);
        CHECK(std::ranges::count(target.components, "Animator", &ScriptComponent::type) == 1);
        CHECK(target.BoundClip(target.components[firstPlayer], lane.strips[0].clip) == 0 &&
              target.clips[0].targetRoot == b);
        CHECK(target.BoundClip(target.components[firstPlayer + 1], lane.strips[0].clip) == -1);
        SceneData undo;
        CHECK(DecodeDocument(drops.Destination(false), undo));
        CHECK(undo.AnimatorFor(5) == -1 && undo.skins[1].animatorRoot == -1);
        CHECK(undo.tracks[0].strips.empty() && undo.clips.empty() &&
              undo.components[firstPlayer].timeline.slots.empty());
        CHECK(ProjectLibrary::DropClip(target, takes, walk->id, drop, drops, error));
        CHECK(target.clips.size() == 1 && lane.strips.size() == 2);
        drop.track = 0;
        CHECK(!ProjectLibrary::DropClip(target, takes, walk->id, drop, drops, error));
        CHECK(lane.strips.size() == 2);
    }
    CHECK_MSG(bind(a) && bind(b), "{}", error);
    CHECK(!bind(a) && scene.clips.size() == 2);
    CHECK(scene.clips[0].channels[0].keys == scene.clips[1].channels[0].keys);
    for (int i = 0; i < 2; ++i)
        scene.tracks.emplace_back().strips.push_back({.clip = i, .start = 3.f + i * .25f, .end = 5, .clipEnd = 2});
    CHECK(history.Commit(scene, "Bind takes", allFields));
    auto first = scene.clips[0].documentID, second = scene.clips[1].documentID;
    auto channel = scene.clips[1].channels[0].documentID;
    auto strip = scene.tracks[1].strips[0].documentID;
    scene.components.push_back({.owner = b,
                                .type = "test.anim",
                                .fields = Vector<ScriptField>(
                                    {{.name = "take", .type = ScriptFieldType::Clip, .target = second}},
                                    GLOBAL_ALLOC)});
    auto verify = [&](SceneData& data, float expected)
    {
        CHECK(data.AnimatorFor(1) == 0 && data.AnimatorFor(5) == 4);
        CHECK(data.skins[0].animatorRoot == 0 && data.skins[1].animatorRoot == 4);
        CHECK(std::ranges::count(data.components, "Animator", &ScriptComponent::type) == 2);
        data.Evaluate(3.5f);
        CHECK(data.nodes[1].pose.position.x == expected && data.nodes[5].pose.position.x == expected * .5f);
        CHECK(data.nodes[3].pose.position.x == expected && data.nodes[7].pose.position.x == expected * .5f);
        CHECK(data.clips[0].targetRoot == a && data.clips[1].targetRoot == b);
        CHECK(data.clips[0].documentID == first && data.clips[1].documentID == second);
        auto cue = std::ranges::find(data.components, "test.anim", &ScriptComponent::type);
        CHECK(cue != data.components.end() && cue->fields[0].target == second &&
              data.tracks[1].strips[0].documentID == strip);
        CHECK(data.tracks[1].strips[0].start == 3.25f && data.tracks[1].strips[0].clipEnd == 2);
        CHECK(data.clips[0].channels[0].keys == data.clips[1].channels[0].keys);
    };
    verify(scene, 1);
    write(1);
    auto revised = model(asset);
    CHECK(ProjectLibrary::UpdateModel(authored, revised, asset.id));
    authored.Evaluate(.5f);
    CHECK(authored.nodes[1].pose.position.x == 4 && authored.nodes[4].pose.position.x == 4);
    CHECK(authored.clips[2].part == walk->id && authored.tracks[1].strips[0].clip == 2);
    CHECK(ProjectLibrary::UpdateModel(scene, revised, asset.id));
    CHECK(scene.clips[1].channels[0].documentID == channel && scene.clips[1].end == 1);
    CHECK(scene.clips[1].targetRoot == b && scene.clips[0].targetRoot == a);
    verify(scene, 4);
    write(2);
    CHECK(ProjectLibrary::UpdateModel(scene, model(asset), asset.id));
    CHECK(!scene.clips[0].issue.empty() && scene.clips[1].channels.empty());
    scene.Evaluate(3.5f);
    CHECK(scene.nodes[1].pose.position.x == 0 && scene.nodes[5].pose.position.x == 0);
    history.Reset(scene);
    auto file = ProjectLibrary::Text(root / "Animation.fndoc");
    auto loose = ProjectLibrary::Text(root / "Portable.fndoc");
    auto cooked = ProjectLibrary::Text(root / "Animation.fscn");
    CHECK(!CookDesktopScene(cooked.c_str(), history.Current(), error, &library));
    CHECK_MSG(SaveDocumentFile(file.c_str(), history.Current(), error, "Art"), "{}", error);
    write(3);
    auto restored = model(asset);
    auto part = restored.clips[1].part;
    CHECK(part != walk->id);
    SceneData broken;
    CHECK_MSG(LoadDocumentFile(file.c_str(), broken, error), "{}", error);
    CHECK(!broken.clips[1].issue.empty() && broken.clips[1].documentID == second);
    for (auto [target, id] : {Pair{a, first}, Pair{b, second}})
        CHECK_MSG(ProjectLibrary::BindClip(broken, restored, part, target, id, error), "{}", error);
    CHECK(history.Commit(broken, "Relink takes", allFields));
    verify(broken, 2);
    SceneData undone;
    CHECK(DecodeDocument(history.Destination(false), undone) && !undone.clips[0].issue.empty());
    CHECK_MSG(SaveDocumentFile(file.c_str(), history.Current(), error, "Art"), "{}", error);
    CHECK_MSG(SaveDocumentFile(loose.c_str(), history.Current(), error), "{}", error);
    fs::rename(root / "Library", root / "Before animation cook");
    char const* args[]{cooker, file.c_str(), cooked.c_str(), nullptr};
    auto* process = SDL_CreateProcess(args, false);
    int code = -1;
    CHECK(process && SDL_WaitProcess(process, true, &code) && code == 0);
    SDL_DestroyProcess(process);
    SceneData batch;
    SharedPtr<ProjectLibrary> reopened;
    CHECK_MSG(LoadProjectDocument(file.c_str(), batch, error, reopened, nullptr, cancel), "{}", error);
    verify(batch, 2);
    fs::rename(folder, root / "Animation sources");
    fs::rename(root / "Library", root / "Animation products");
    SceneData player, portable;
    CHECK_MSG(LoadCookedScene(cooked.c_str(), player, error), "{}", error);
    CHECK_MSG(LoadDocumentFile(loose.c_str(), portable, error), "{}", error);
    verify(player, 2);
    verify(portable, 2);
    std::erase_if(portable.components, [&](auto& c) { return c.type == "Animator" && c.owner == a; });
    history.Reset(portable);
    CHECK_MSG(SaveDocumentFile(loose.c_str(), history.Current(), error), "{}", error);
    SceneData removed;
    CHECK_MSG(LoadDocumentFile(loose.c_str(), removed, error), "{}", error);
    CHECK(removed.AnimatorFor(1) == SceneData::missingAnimator && removed.AnimatorFor(5) == 4);
    removed.Evaluate(3.5f);
    CHECK(removed.nodes[1].pose.position.x == 0 && removed.nodes[5].pose.position.x == 1);
    fs::rename(root / "Animation sources", folder);
    fs::rename(root / "Animation products", root / "Library");
}

static void CheckCameraAndVolumeImport(fs::path const& root)
{
    auto path = root / "media.gltf";
    auto write = [&](char const* resolution)
    {
        std::ofstream(path) << R"({"asset":{"version":"2.0"},"extensionsUsed":["EXT_foundation_volumes","EXT_camera_lens"],
"buffers":[{"byteLength":4,"uri":"data:application/octet-stream;base64,ADwAQA=="}],
"bufferViews":[{"buffer":0,"byteLength":4}],
"cameras":[{"type":"perspective","perspective":{"znear":0.1,"zfar":9000,"yfov":0.9},
"extensions":{"EXT_camera_lens":{"projection":"fisheyeEquisolid","fStop":0}}}],
"nodes":[{"camera":0},{"extensions":{"EXT_foundation_volumes":{"bufferView":0,"resolution":)" << resolution <<
R"(,"boundsMin":[-1,-2,-3],"boundsMax":[1,2,3],"densityScale":0.25,"albedo":[0.1,0.2,0.3]}}},
{"extensions":{"EXT_foundation_volumes":{"bufferView":0,"resolution":[2,1,1],"boundsMin":[0,0,0],"boundsMax":[1,1,1]}}}],
"scenes":[{"nodes":[0,1,2]}],"scene":0})";
    };
    String error;
    Asset::FImportedScene imported;
    write("[2,1,1]");
    CHECK_MSG(Asset::ImportGltf(ProjectLibrary::Text(path).c_str(), imported, error), "{}", error);
    CHECK(imported.cameras.size() == 1 && imported.cameras[0].farClip == 9000 &&
          imported.cameras[0].projection == int(CameraProjection::FisheyeEquisolid) && !imported.cameras[0].lens.dof);
    CHECK(imported.volumes.size() == 2 && imported.textures.size() == 1);
    CHECK(imported.volumes[0].maxDensity == 2 && imported.volumes[0].densityScale == .25f &&
          imported.volumes[1].maxDensity == 2 && imported.volumes[1].densityScale == 1);
    SceneData scene;
    scene.Adopt(std::move(imported));
    CHECK(scene.textures.empty() && scene.volumes[0].density == scene.volumes[1].density);
    CHECK(scene.volumes[0].density->GetDimension() == RHITextureDimension::E3D);
    CHECK(scene.volumes[0].medium.selfShadowing && scene.volumes[1].medium.selfShadowing);
    for (auto invalid : {"[1,2,1]", "[2,2,1]", "[0,1,1]", "[1.5,1,1]"})
    {
        write(invalid);
        CHECK(!Asset::ImportGltf(ProjectLibrary::Text(path).c_str(), imported, error));
    }
    fs::remove(path);
}

int main(int argc, char** argv)
{
    if (argc != 3)
        return 1;
    char uuid[40];
    auto root = fs::absolute(argv[1]) / FUUID::Generate().Format(uuid, sizeof(uuid));
    CHECK(fs::create_directory(root));
    CheckCameraAndVolumeImport(root);
    CheckProjectStartup(root);
    auto source = root / "original";
    fs::create_directory(source);
    auto doc = ProjectLibrary::Text(root / "Scene.fndoc");
    auto model = ProjectLibrary::Text(source / "model.gltf");
    constexpr float points[][5] = {{0, 0, 0, 0, 0}, {1, 0, 0, 1, 0}, {0, 1, 0, 0, 1}};
    std::ofstream(source / "triangle.bin", std::ios::binary)
        .write(reinterpret_cast<char const*>(points), sizeof(points));
    String json = R"({"asset":{"version":"2.0"},"extensionsUsed":["KHR_texture_transform","KHR_materials_unlit","EXT_foundation_environment"],
"buffers":[{"uri":"triangle.bin","byteLength":60}],"bufferViews":[{"buffer":0,"byteLength":60,"byteStride":20}],"accessors":[
{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},
{"bufferView":0,"byteOffset":12,"componentType":5126,"count":3,"type":"VEC2"}],
"images":[{"uri":"color.png"}],"textures":[{"source":0}],
"materials":[{"doubleSided":true,"alphaMode":"MASK","alphaCutoff":0.625,"extensions":{"KHR_materials_unlit":{}},
"pbrMetallicRoughness":{"baseColorTexture":{"index":0,"texCoord":1,
"extensions":{"KHR_texture_transform":{"texCoord":0,"offset":[0.25,-0.5],"scale":[-2,3],"rotation":1.25}}}},
"emissiveTexture":{"index":0,"extensions":{"KHR_texture_transform":{"offset":[0.5,0]}}}}],
"meshes":[{"primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":1,"TEXCOORD_1":1},"material":0}]}],"nodes":[{"mesh":0}],
"scenes":[{"nodes":[0],"extensions":{"EXT_foundation_environment":{"type":"hdri","uri":"light.hdr"}}}],"scene":0})";
    auto checkUVs = [](GSMaterial const& m)
    {
        CHECK(m.baseColorTexture == 0 && m.emissiveTexture == 0);
        CHECK(m.baseColorUV.offset == float2(.25f, -.5f) && m.baseColorUV.scale == float2(-2, 3));
        CHECK(m.baseColorUV.rotation == 1.25f);
        CHECK(m.emissiveUV.offset == float2(.5f, 0) && m.emissiveUV.scale == float2(1) && m.emissiveUV.rotation == 0);
        CHECK(m.normalUV == GSUVTransform{});
    };
    std::ofstream(source / "model.gltf") << json;
    float environment[] = {1.f, .5f, .25f, 1.f};
    SaveHDR(environment, 1, 1, ProjectLibrary::Text(source / "light.hdr"));
    Vector<unsigned char> pixels(128 * 128 * 4, 255, GLOBAL_ALLOC);
    for (int y = 0; y < 128; ++y)
        for (int x = 0; x < 128; ++x)
        {
            size_t offset = 4 * (y * 128 + x);
            pixels[offset] = uint8_t(2 * x);
            pixels[offset + 1] = uint8_t(2 * y);
            pixels[offset + 2] = uint8_t(x + y);
        }
    SavePNG(pixels.data(), 128, 128, ProjectLibrary::Text(source / "color.png"));
    String error;
    auto library = ProjectLibrary::Open(doc.c_str(), "Art", true, error);
    CHECK(library);
    CHECK(!ProjectLibrary::Open(doc.c_str(), "../escape", true, error));
    error.clear();
    ProjectAsset entry;
    CHECK_MSG(library->Import(model.c_str(), entry, error), "{}", error);
    CHECK(library->Entries()->size() == 3);
    CHECK(entry.catalog &&
          std::ranges::any_of(entry.catalog->parts, [](auto const& part)
                              { return part.type == PartType::Texture && part.uri == "color.png"; }));
    CheckCatalog(*library, root / "Art");
    CheckSkin(*library, root / "Art");
    CheckClipBindings(*library, root, argv[2]);
    std::atomic_bool cancel{};
    SceneData scene;
    CHECK_MSG(library->Model(entry, scene, nullptr, cancel, error), "{}", error);
    CHECK(scene.meshes.size() == 1 && scene.textures.size() == 1);
    CHECK(scene.materials[0].cullMode == GSCullMode::Back);
    CHECK(scene.materials[1].cullMode == GSCullMode::None);
    CHECK(scene.materials[1].alphaMode == GSAlphaMode::Discard && scene.materials[1].alphaCutoff == .625f &&
          scene.materials[1].unlit == 1);
    checkUVs(scene.materials[1]);
    CHECK(scene.meshes[0].source->vertices[1].uv == float2(1, 0));
    CHECK(scene.meshes[0].source->lightmapUV[1] == float2(1, 0));
    CHECK(scene.environmentMap && !scene.environmentAsset.empty());
    auto asset = *library->Find(scene.textures[0].assetID);
    CHECK(asset.mipmaps); // New external textures generate mips by default.
    auto metadata = fs::u8path(library->Source(asset).c_str());
    metadata += ".meta";
    std::ofstream(metadata) << "id " << asset.id.c_str() << "\nmipmaps 0\n";
    CHECK_MSG(library->Scan(error), "{}", error);
    CHECK(library->Find(asset.id)->mipmaps);
    JobSystem textureJobs(JobSystemDesc{.workerCount = 1, .allocator = GLOBAL_ALLOC, .name = "Mip regression"});
    auto cold = library->MaterialTexture(scene.textures[0], &textureJobs, &error);
    CHECK_MSG(cold && error.empty(), "{}", error);
    CHECK(cold->GetNumMips() == 8 && cold->GetFormat() == RHIResourceFormat::Bc7Srgb && cold->bytes.Backing());
    auto embedded = scene.textures[0];
    embedded.assetID.clear();
    embedded.sourceRevision.clear();
    auto inlineProduct = library->MaterialTexture(embedded, &textureJobs, &error);
    CHECK(inlineProduct && inlineProduct->GetNumMips() == 8 && inlineProduct->bytes.Backing());
    CHECK(library->SetMipmaps(asset, false, error) && library->Scan(error));
    CHECK(!library->Find(asset.id)->mipmaps);
    auto baseOnly = library->MaterialTexture(scene.textures[0], nullptr, &error);
    CHECK(baseOnly && baseOnly->GetNumMips() == 1);
    CHECK(library->SetMipmaps(asset, true, error));
    auto oldRevision = scene.textures[0].sourceRevision;
    auto geometry = library->Geometry(*scene.meshes[0].source, {.rigid = true});
    CHECK(!geometry.empty());
    {
        DocumentIO::Reader reader{geometry.Bytes()};
        reader.backing = geometry;
        SharedPtr<const CookedGeometry> decoded;
        Asset::Mesh decodedMesh;
        CHECK(ReadCookedGeometry(reader, decodedMesh, decoded, true) && reader.Done());
        CHECK(decoded && decoded->mesh.topology && decoded->mesh.topology->Count(MeshShell::Open) == 1);
        CHECK(decoded->mesh.topology->Shell(0) == MeshShell::Open);
    }
    auto tex = library->Texture(scene.textures[0].image, true, nullptr);
    CHECK(tex->GetNumMips() == 8 && tex->GetFormat() == RHIResourceFormat::Bc7Srgb);
    for (size_t offset = 0; offset < tex->bytes.size(); offset += 16)
    {
        bc7decomp::color_rgba block[16];
        CHECK(bc7decomp::unpack_bc7(tex->bytes.data() + offset, block));
        for (auto const& pixel : block)
            CHECK(pixel.a == 255);
    }
    scene.materials[1].roughnessFactor = .37f;
    scene.materials[1].cullMode = GSCullMode::Front;
    scene.components.push_back(
        {.owner = scene.nodes[0].documentID,
         .type = "test.material",
         .fields = Vector<ScriptField>(
             {{.name = "mesh", .type = ScriptFieldType::Mesh, .target = scene.meshes[0].documentID}}, GLOBAL_ALLOC)});
    DocumentHistory history;
    history.Reset(scene);
    CHECK(SaveDocumentFile(doc.c_str(), history.Current(), error, "Art"));
    CHECK(fs::file_size(fs::u8path(doc.c_str())) < pixels.size());
    auto sourceImage = fs::u8path(library->Source(asset).c_str());
    auto moved = sourceImage.parent_path() / "renamed.png";
    fs::rename(sourceImage, moved);
    auto sourceMeta = sourceImage, movedMeta = moved;
    sourceMeta += ".meta";
    movedMeta += ".meta";
    fs::rename(sourceMeta, movedMeta);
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
    CHECK(library->Find(entry.id)->catalog->Encode() == entry.catalog->Encode());
    CHECK(recovered.environmentMap && recovered.environmentAsset == scene.environmentAsset);
    CHECK(recovered.textures[0].image->bytes[0] == 42 && recovered.textures[0].assetID == asset.id);
    CHECK(recovered.materials[1].roughnessFactor == .37f &&
          recovered.components[0].fields[0].target == recovered.meshes[0].documentID);
    CHECK(recovered.materials[0].cullMode == GSCullMode::Back);
    CHECK(recovered.materials[1].cullMode == GSCullMode::Front);
    checkUVs(recovered.materials[1]);
    CHECK(std::ranges::equal(library->Geometry(*recovered.meshes[0].source, {.rigid = true}), geometry));
    history.Reset(recovered);
    auto cooked = ProjectLibrary::Text(root / "standalone.fscn");
    CHECK_MSG(CookDesktopScene(cooked.c_str(), history.Current(), error, library.get()), "{}", error);
    // Store the same texture inside a GLB BIN chunk, retaining the external triangle buffer.
    std::ifstream png(moved, std::ios::binary);
    String bin{std::istreambuf_iterator<char>(png), {}};
    png.close();
    auto count = Format("{}", bin.size());
    auto replace = [&](StringView field, String const& value)
    {
        auto at = json.find(field);
        CHECK(at != String::npos);
        json.replace(at, field.size(), value);
    };
    replace("\"buffer\":0", "\"buffer\":1");
    replace("\"alphaMode\":\"MASK\"", "\"alphaMode\":\"BLEND\"");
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
    CHECK(packed.materials[1].alphaMode == GSAlphaMode::Blended && packed.materials[1].unlit == 1);
    CHECK(packed.textures.size() == 1 && packed.textures[0].assetID == entry.id && !packed.textures[0].part.empty());
    {
        auto placement = ProjectLibrary::Text(root / "Placed.fndoc");
        SceneData target, material;
        DocumentHistory assignments;
        CHECK_MSG(LoadDocumentFile(placement.c_str(), target, error), "{}", error);
        assignments.Reset(target);
        auto id = entry.catalog->At(PartType::Material, 0)->id;
        for (auto index : {0, 2})
        {
            CHECK_MSG(library->Model(entry, material, nullptr, cancel, error, false, &id), "{}", error);
            CHECK(ProjectLibrary::AssignMaterial(target, target.instances[index].documentID, material, assignments));
            CHECK(assignments.Commit(target, "Assign material", allFields));
        }
        CHECK(target.textures.size() == 1 && target.textures[0].assetID == entry.id);
        CHECK_MSG(SaveDocumentFile(placement.c_str(), assignments.Current(), error, "Art"), "{}", error);
        SceneData linked;
        CHECK_MSG(LoadDocumentFile(placement.c_str(), linked, error), "{}", error);
        CHECK(linked.textures.front().part == packed.textures.front().part);
        checkUVs(linked.materials[linked.instances[2].material]);
        auto result = ProjectLibrary::Text(root / "Placed.fscn");
        CHECK_MSG(CookDesktopScene(result.c_str(), assignments.Current(), error, library.get()), "{}", error);
    }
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
        CHECK(std::ranges::any_of(fs::directory_iterator(output / "PCVK-v4"),
                                  [&](auto& file) { return file.path().extension() == extension; }));
    CheckEnvironmentFormat(*library, textureJobs);
    CheckEnvironmentSplit(*library, textureJobs);
    fs::rename(root / "Art", root / "Hidden sources");
    SceneData player;
    CHECK(LoadCookedScene(cooked.c_str(), player, error) && player.meshes[0].assetID.empty() &&
          player.textures[0].image->GetFormat() == RHIResourceFormat::Bc7Srgb &&
          player.textures[0].image->GetNumMips() == 8);
    CHECK(player.materials[1].cullMode == GSCullMode::Front);
    checkUVs(player.materials[1]);
    auto placed = ProjectLibrary::Text(root / "Placed.fscn");
    SceneData standalone;
    CHECK_MSG(LoadCookedScene(placed.c_str(), standalone, error), "{}", error);
    CHECK(standalone.nodes.size() == 2 && standalone.instances.size() == 4 && standalone.textures.size() == 1);
    CHECK(!LoadDocumentFile(doc.c_str(), recovered, error));
    fs::remove_all(root);
    return 0;
}
