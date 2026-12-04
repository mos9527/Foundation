#include "../Document.hpp"
#include "../HierarchySelection.hpp"
#include <SDL3/SDL.h>
#include <cstdio>

using namespace Editor;

namespace
{
    SceneData Fixture()
    {
        SceneData s;
        s.nodes.push_back({.name = "Animated parent"});
        s.nodes.push_back({.name = "Key", .parent = 0});
        s.order = {0, 1};
        s.lights.push_back({1, {.flags = kGSLightTypePoint, .color = {1, 1, 1}, .power = 20}});
        s.cameras.push_back({.node = 0, .fov = 50, .nearClip = .1f, .projection = 4, .orthoHalfSize = {2, 2}});
        s.clips.emplace_back().channels.emplace_back();
        auto& ch = s.clips[0].channels[0];
        ch.node = 0;
        ch.times = {0, 1};
        ch.values = {float4(0), float4(1)};
        s.tracks.emplace_back().strips.push_back({.clip = 0, .end = 1, .clipEnd = 1});
        auto cpu = std::make_shared<Asset::Mesh>();
        cpu->vertices.resize(3);
        cpu->vertices[1].position.x = 1;
        cpu->vertices[2].position.y = 1;
        cpu->indices = {0, 1, 2};
        s.meshes.push_back({.source = cpu, .node = 0});
        s.materials.emplace_back();
        s.materialNames.emplace_back("Clay");
        auto image = ConstructShared<FTexture>(GLOBAL_ALLOC, GLOBAL_ALLOC);
        image->Initialize(RHIResourceFormat::R8Unorm, RHITextureDimension::E2D, 2, 2, 1);
        image->bytes = {0, 63, 127, 255};
        s.textures.push_back({.image = image, .name = "Mask"});
        s.textures.push_back({.image = image, .name = "Mask alias"});
        s.materials[0].baseColorTexture = 1;
        s.instances.push_back({.node = 0, .motionID = 1});
        return s;
    }

    void CheckHierarchySelection()
    {
        using Row = HierarchyRow;
        const Row a{Row::Node, 4}, b{Row::Node, 0}, c{Row::Node, 2}, d{Row::Node, 1}, view{Row::Viewport, 1};
        const Row displayed[]{a, b, c, d, view};
        HierarchySelection selection;
        auto expect = [&](Row primary, Row anchor, std::initializer_list<Row> items)
        {
            CHECK(selection.rows == std::set<Row>(items));
            CHECK(selection.primary == primary && selection.anchor == anchor);
        };
        selection.Click(c, displayed, false, false);
        selection.Click(a, displayed, false, true);
        expect(a, c, {a, b, c});
        selection.Click(view, displayed, false, true);
        expect(view, c, {c, d, view});
        selection.Click(a, displayed, true, true);
        expect(a, c, {a, b, c, d, view});
        selection.Click(b, displayed, true, false);
        expect(a, c, {a, c, d, view});
        selection.Click(view, displayed, false, false);
        selection.Click(view, displayed, true, false);
        expect({}, {}, {});

        selection.PickNode(b.index, PickMode::Single);
        selection.PickNode(c.index, PickMode::Toggle);
        expect(c, c, {b, c});
        selection.PickNode(-1, PickMode::Toggle);
        expect(c, c, {b, c});
        // All visible instances of both nodes are outlined, including IDs spanning two words.
        std::vector<int> instances(34, a.index);
        instances[0] = instances[32] = b.index;
        instances[31] = c.index;
        std::vector<uint32_t> mask;
        selection.BuildInstanceMask(instances, mask);
        CHECK(mask.size() == 2 && mask[0] == 0x80000001u && mask[1] == 1);
        selection.PickNode(b.index, PickMode::Toggle);
        expect(c, c, {c});
        selection.PickNode(b.index, PickMode::Toggle);
        selection.PickNode(b.index, PickMode::Single);
        expect(b, b, {b});
        selection.PickNode(b.index, PickMode::ContextMenu);
        expect(b, b, {b});
        selection.PickNode(b.index, PickMode::Single);
        expect({}, {}, {});
        selection.BuildInstanceMask(instances, mask);
        CHECK(mask.empty());

        // A new filter can hide the anchor or rows between the endpoints.
        const Row filtered[]{a, d};
        selection.Replace(c);
        selection.Click(a, filtered, false, true);
        expect(a, a, {a});
        selection.Click(d, filtered, false, true);
        expect(d, a, {a, d});
        selection.Click(view, displayed, true, false);
        selection.Click(a, filtered, true, true);
        expect(a, a, {a, d, view});
        selection.RemapNodes([&](int old) { return old == a.index ? -1 : b.index; });
        expect(b, b, {b, view});
        selection.Remove(view);
        expect(b, b, {b});

        auto scene = Fixture();
        DocumentHistory history;
        history.Reset(scene);
        selection.Click(d, displayed, true, false);
        selection.Click(view, displayed, true, false);
        CHECK(selection.PrimaryNode() == -1);
        std::vector<int> cameras;
        selection.ForVisibilityTargets(view, [&](int i) { cameras.push_back(i); });
        CHECK(cameras.size() == 1 && cameras.front() == view.index && !history.Modified());
        selection.ForVisibilityTargets(d, [&](int i) { scene.nodes[i].visible = false; });
        CHECK(history.Commit(scene, "Set Visibility", Fields(Section::Nodes)));
        CHECK(history.Step(false)->changes.size() == 2 && !scene.nodes[0].visible && !scene.nodes[1].visible);
        CHECK(ApplyPropertyEdit(scene, *history.Step(false), false));
        history.Accept(false);
        CHECK(scene.nodes[0].visible && scene.nodes[1].visible && !history.Step(false));
        CHECK(ApplyPropertyEdit(scene, *history.Step(true), true));
        history.Accept(true);
        CHECK(!scene.nodes[0].visible && !scene.nodes[1].visible);
        selection.Replace(b);
        selection.ForVisibilityTargets(d, [&](int i) { scene.nodes[i].visible = true; });
        CHECK(selection.PrimaryNode() == b.index && !scene.nodes[0].visible && scene.nodes[1].visible);
    }
    void CheckDesktopCook(char const* folder)
    {
        auto scene = Fixture();
        auto color = std::make_shared<FTexture>(GLOBAL_ALLOC);
        color->Initialize(RHIResourceFormat::R8G8B8A8Srgb, RHITextureDimension::E2D, 7, 5);
        color->bytes.resize(color->GetSize(), 189);
        color->GenerateMips();
        scene.textures.push_back({.image = color, .name = "Color"});
        scene.textures.push_back({.image = color, .name = "Color alias"});
        auto skinned = std::make_shared<Asset::Mesh>(*scene.meshes[0].source);
        skinned->joints.resize(3, glm::uvec4(0));
        skinned->weights.resize(3, float4(1, 0, 0, 0));
        auto& skin = scene.skins.emplace_back();
        skin.joints.push_back(1);
        skin.inverseBind.push_back(mat4(1));
        scene.meshes.push_back({.source = skinned, .node = 1, .skin = 0});
        auto curve = std::make_shared<Asset::Curve>();
        curve->leaves.push_back({{0, 0, 0}, .1f, {0, 1, 0}, .1f});
        curve->bounds = {float3(-.1f), float3(1.1f)};
        auto hair = std::make_shared<Asset::Mesh>();
        hair->curve = curve;
        scene.meshes.push_back({.source = hair, .node = 1});
        scene.nodes[1].tag = "test.rig";
        DocumentHistory history;
        history.Reset(scene);
        String path = Format("{}/cook-{}.fscn", folder, SDL_GetTicksNS()), error;
        scene.components.push_back(
            {.owner = scene.nodes[1].documentID,
             .type = "test.cue",
             .fields = {{.name = "lamp", .type = ScriptFieldType::Light, .target = scene.lights[0].documentID}}});
        CHECK(history.Commit(scene, "Bind cue", Fields(Section::Components)));
        auto checkpoint = history.Step(false);
        CHECK_MSG(CookDesktopScene(path.c_str(), history.Current(), error), "{}", error);
        SceneData loaded;
        CHECK_MSG(LoadCookedScene(path.c_str(), loaded, error), "{}", error);
        CHECK(history.Modified() && history.Step(false) == checkpoint &&
              color->GetFormat() == RHIResourceFormat::R8G8B8A8Srgb);
        CHECK(loaded.nodes[1].documentID == scene.nodes[1].documentID && loaded.nodes[1].tag == "test.rig");
        CHECK(loaded.tracks[0].strips[0].documentID == scene.tracks[0].strips[0].documentID);
        CHECK(loaded.components[0].owner == loaded.nodes[1].documentID &&
              loaded.components[0].fields[0].target == loaded.lights[0].documentID);
        CHECK(loaded.textures[0].image->bytes == scene.textures[0].image->bytes);
        auto image = loaded.textures[2].image;
        CHECK(image == loaded.textures[3].image && image->GetFormat() == RHIResourceFormat::Bc7Srgb);
        CHECK(image->GetNumMips() == color->GetNumMips() && image->bytes.size() == 96);
        auto& g = *loaded.meshes[0].cooked;
        CHECK(g.mesh.vertexCount == 3 && g.mesh.lods.at(0).indexCount == 3 && g.mesh.dagMeshlets.count == 1);
        CHECK(loaded.meshes[1].source->weights == skinned->weights && !loaded.meshes[1].cooked);
        CHECK(loaded.meshes[2].cooked->curve.vertices.count == 8 && loaded.meshes[2].cooked->curve.indices.count == 12);
        CHECK(loaded.meshes[2].source->curve->leaves[0].p1 == curve->leaves[0].p1);
        size_t size{}, secondSize{};
        UniquePtr<void, decltype(&SDL_free)> first(SDL_LoadFile(path.c_str(), &size), &SDL_free);
        CHECK(first && size > 16 && !std::memcmp(first.get(), "FSCN", 4));
        CHECK(CookDesktopScene(path.c_str(), history.Current(), error));
        UniquePtr<void, decltype(&SDL_free)> second(SDL_LoadFile(path.c_str(), &secondSize), &SDL_free);
        CHECK(second && secondSize == size && !std::memcmp(first.get(), second.get(), size));
        auto original = loaded.meshes[0].source;
        CHECK(SDL_SaveFile(path.c_str(), first.get(), size - 1));
        CHECK(!LoadCookedScene(path.c_str(), loaded, error) && loaded.meshes[0].source == original);
        static_cast<uint8_t*>(first.get())[8] ^= 1;
        CHECK(SDL_SaveFile(path.c_str(), first.get(), size));
        CHECK(!LoadCookedScene(path.c_str(), loaded, error) && error.find("profile") != String::npos);
        CHECK(SDL_RemovePath(path.c_str()));
    }
} // namespace

int main(int argc, char** argv)
{
    if (argc != 2)
        return 2;
    CheckHierarchySelection();
    CheckDesktopCook(argv[1]);
    auto s = Fixture();
    DocumentHistory h;
    h.Reset(s);
    auto id = s.nodes[1].documentID;
    auto stripID = s.tracks[0].strips[0].documentID;
    std::vector<ChangeOrigin> events;
    h.changed = [&](DocumentEdit const&, ChangeOrigin origin) { events.push_back(origin); };
    // An arbitrary number of previews produces one saved edit. Evaluated poses are not authored fields.
    for (int i = 0; i <= 10; ++i)
        s.nodes[1].rest.position.x = float(i);
    s.Evaluate(.5f);
    CHECK(h.Commit(s, "Move Light", Fields(Section::Nodes)));
    CHECK(h.Step(false)->changes.size() == 1 && h.Step(false)->changes.front().before->id == id);
    CHECK(!h.Commit(s, "No change", allFields));
    auto move = [&](bool redo)
    {
        if (!ApplyPropertyEdit(s, *h.Step(redo), redo))
        {
            SceneData restored;
            CHECK(DecodeDocument(h.Destination(redo), restored));
            s = std::move(restored);
        }
        h.Accept(redo);
    };
    move(false);
    CHECK(!h.Modified() && s.nodes[1].rest.position.x == 0);
    s.Evaluate(.8f);
    CHECK(!h.Commit(s, "Preview", allFields) && h.Step(true));
    move(true);
    CHECK(s.nodes[1].rest.position.x == 10 && s.nodes[1].documentID == id);
    CHECK(events.size() == 3 && events[1] == ChangeOrigin::Undo && events[2] == ChangeOrigin::Redo);
    s.nodes.push_back({.name = "New parent", .rest = {.position = {2, 0, 0}}});
    s.order.push_back(2);
    CHECK(h.Commit(s, "Add Parent", allFields));
    s.Evaluate(.5f);
    auto worldBefore = s.nodes[0].world;
    auto offsetBefore = s.nodes[0].animationTranslationOffset;
    CHECK(!s.Reparent(0, 1));
    CHECK(!h.Commit(s, "Invalid reparent", allFields));
    CHECK(s.Reparent(0, 2));
    CHECK(h.Commit(s, "Reparent Subtree", Fields(Section::Order) | Fields(Section::Nodes)));
    s.Evaluate(.5f);
    auto offsetAfter = s.nodes[0].animationTranslationOffset;
    CHECK(offsetAfter != offsetBefore && s.nodes[0].world == worldBefore);
    move(false);
    s.Evaluate(.5f);
    CHECK(s.order[0] == 0 && s.nodes[0].parent == -1 && s.nodes[0].animationTranslationOffset == offsetBefore);
    move(true);
    s.Evaluate(.5f);
    CHECK(s.order[0] == 2 && s.nodes[0].parent == 2 && s.nodes[0].animationTranslationOffset == offsetAfter);
    CHECK(s.nodes[0].world == worldBefore && s.nodes[1].documentID == id);
    move(false);
    move(false);
    s.materials[0].roughnessFactor = .25f;
    s.materials[0].metallicFactor = .75f;
    CHECK(h.Commit(s, "Apply Material Preset", Fields(Section::Materials)));
    CHECK(h.Step(false)->changes.front().fields.size() == 2);
    move(false);
    CHECK(s.materials[0].roughnessFactor == 0 && s.materials[0].metallicFactor == 0);
    move(true);
    CHECK(s.materials[0].roughnessFactor == .25f && s.materials[0].metallicFactor == .75f);
    h.MarkSaved();
    String path = Format("{}/history-{}.fndoc", argv[1], SDL_GetTicksNS()), error;
    CHECK_MSG(SaveDocumentFile(path.c_str(), h.Current(), error), "{}", error);
    Vector<GeometryHandle> geo(GLOBAL_ALLOC);
    Vector<TextureHandle> textures(GLOBAL_ALLOC);
    s.DeleteSubtree(0, geo, textures);
    CHECK(h.Commit(s, "Delete Subtree", allFields) && s.order.empty());
    move(false);
    CHECK(!h.Modified() && s.order.size() == 2 && s.lights[0].node == 1 && s.clips[0].channels[0].node == 0);
    CHECK(s.meshes[0].source->indices.size() == 3 && s.tracks[0].strips[0].documentID == stripID);
    s.lights[0].light.power = 99;
    CHECK(h.Commit(s, "Edit Light", Fields(Section::Lights)) && !h.Step(true));
    CHECK(h.Step(false)->changes.front().fields == std::vector<StringView>{"power"});
    CHECK(!SaveDocumentFile(Format("{}/no-such-folder/scene.fndoc", path).c_str(), h.Current(), error));
    SceneData disk;
    CHECK_MSG(LoadDocumentFile(path.c_str(), disk, error), "{}", error);
    CHECK(disk.nodes[1].documentID == id && disk.lights[0].light.power == 20);
    CHECK(disk.meshes[0].source->indices == s.meshes[0].source->indices && disk.cameras[0].projection == 4);
    CHECK(disk.textures[0].documentID != disk.textures[1].documentID);
    CHECK(disk.materials[0].baseColorTexture == 1 && disk.textures[0].image == disk.textures[1].image);
    CHECK(disk.textures[0].image->bytes == s.textures[0].image->bytes);
    h.Reset(disk);
    CHECK(!h.Modified() && !h.Step(false) && !h.Step(true));
    // V1 node records ended immediately before the empty role tag length.
    auto legacy = h.Current();
    for (auto& row : legacy[size_t(Section::Lights)])
    {
        auto old = std::make_shared<DocumentRow>(*row);
        old->values.resize(old->values.size() - sizeof(float));
        row = old;
    }
    for (uint32_t version : {3u, 2u, 1u})
    {
        if (version == 1)
            for (auto& row : legacy[size_t(Section::Nodes)])
            {
                auto old = std::make_shared<DocumentRow>(*row);
                old->values.resize(old->values.size() - sizeof(uint64_t));
                row = old;
            }
        CHECK(SaveModelTemplate(path.c_str(), legacy, error));
        size_t size{};
        UniquePtr<void, decltype(&SDL_free)> file(SDL_LoadFile(path.c_str(), &size), &SDL_free);
        auto* bytes = static_cast<uint8_t*>(file.get());
        std::memcpy(bytes + sizeof("Foundation document"), &version, sizeof(version));
        size_t offset = sizeof("Foundation document") + sizeof(version);
        for (size_t k = 0; k < size_t(Section::Components); ++k)
        {
            offset += sizeof(uint64_t);
            for (auto& row : legacy[k])
                offset += 24 + row->values.size();
        }
        // Versions 1 and 2 went straight from tracks to the resource tables.
        if (version < 3)
        {
            std::memmove(bytes + offset, bytes + offset + 8, size - offset - 8);
            size -= 8;
        }
        CHECK(SDL_SaveFile(path.c_str(), bytes, size));
        CHECK_MSG(LoadDocumentFile(path.c_str(), disk, error), "{}", error);
        CHECK(disk.components.empty() && disk.nodes[1].documentID == id && disk.nodes[1].tag.empty() &&
              disk.lights[0].light.power == 20 && disk.lights[0].intensityScale == 1);
    }
    CHECK(SDL_SaveFile(path.c_str(), "bad", 3));
    CHECK(!LoadDocumentFile(path.c_str(), disk, error) && disk.nodes.size() == 2);
    char const handAuthored[] =
        R"({"format":"Foundation Scene","version":1,"nodes":[{"id":7,"name":"Hand edited","position":[1,2,3]}]})";
    CHECK(SDL_SaveFile(path.c_str(), handAuthored, sizeof(handAuthored) - 1));
    CHECK_MSG(LoadDocumentFile(path.c_str(), disk, error), "{}", error);
    CHECK(disk.nodes.size() == 1 && disk.nodes[0].documentID == 7 && disk.nodes[0].rest.position == float3(1, 2, 3));
    for (const char* malformed :
         {"{", "{}", R"({"format":"Foundation Scene","version":1,"nodes":[{"id":7,"scale":[1]}]})"})
    {
        CHECK(SDL_SaveFile(path.c_str(), malformed, std::strlen(malformed)));
        CHECK(!LoadDocumentFile(path.c_str(), disk, error) && !error.empty() && disk.nodes.size() == 1);
    }
    SDL_RemovePath(path.c_str());
    std::puts("Document history, notifications, identity, branching and save/open passed.");
}
