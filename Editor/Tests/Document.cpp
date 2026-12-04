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
} // namespace

int main(int argc, char** argv)
{
    if (argc != 2)
        return 2;
    CheckHierarchySelection();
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
        CHECK(SaveDocumentFile(path.c_str(), legacy, error));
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
    SDL_RemovePath(path.c_str());
    std::puts("Document history, notifications, identity, branching and save/open passed.");
}
