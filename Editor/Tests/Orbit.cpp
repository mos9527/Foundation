#include "../PlaySession.hpp"
#include "../ProjectLibrary.hpp"

using namespace Editor;
namespace fs = std::filesystem;

static void Perform(const DocumentImage& snapshot, const fs::path& packages, ProjectLibrary* library)
{
    SceneData world;
    PlaySession play(world);
    String error;
    CHECK_MSG(play.Start(snapshot, {}, error, packages, library), "{}", error);
    auto node = [&](const char* name)
    {
        auto it = std::ranges::find_if(world.nodes, [&](auto& n) { return n.name == name; });
        CHECK(it != world.nodes.end());
        return int(it - world.nodes.begin());
    };
    auto face = node("Face"), left = node("Morning star"), right = node("Evening star");
    auto mesh = [&](int owner) -> Editor::Mesh&
    {
        auto it = std::ranges::find(world.meshes, owner, &Editor::Mesh::node);
        CHECK(it != world.meshes.end() && it->Deformable());
        return *it;
    };
    CHECK(&mesh(left) != &mesh(right) && mesh(left).source == mesh(right).source);
    CHECK(mesh(left).skin < 0 && mesh(face).skin >= 0 && !mesh(face).detached);
    auto& keys = world.nodes[face].shapeKeys;
    CHECK(keys.size() == 5 && keys.front().name == "Blink.L" && keys.back().name == "Blush");
    CHECK(mesh(face).PackDeformed(world.skins, world.nodes));
    auto rest = mesh(face).palette;
    auto advance = [&](int ticks)
    {
        for (int i = 0; i < ticks; ++i)
            CHECK_MSG(play.Advance(play.tickSeconds, false, error), "{}", error);
    };
    advance(24);
    CHECK(keys[0].Value() > .7f && keys[1].Value() > .7f && keys[4].Value() > .35f);
    auto actions = play.Actions();
    for (size_t i = 0; i < actions.size(); ++i)
        if (actions[i].name == "wink" || actions[i].name == "smile")
            play.SetAxis(i, 1);
    advance(38);
    CHECK(keys[0].Value() == 1 && keys[1].Value() == 0 && keys[4].Value() == 1);
    CHECK(mesh(face).PackDeformed(world.skins, world.nodes) && mesh(face).palette != rest);
    CHECK(mesh(left).PackDeformed(world.skins, world.nodes) && mesh(right).PackDeformed(world.skins, world.nodes));
    CHECK(mesh(left).cachedWeights[0] < .01f && mesh(right).cachedWeights[0] > .99f);
    play.ClearInput();
    advance(23);
    CHECK(!keys[0].overrideWeight && keys[0].Value() == 0 && keys[4].Value() < .8f);
}

void TestOrbit(const fs::path& source, const fs::path& packages, const fs::path& work)
{
    char uuid[40];
    auto root = work / Format("orbit-{}", FUUID::Generate().Format(uuid, sizeof(uuid))).c_str();
    CHECK(fs::create_directory(root));
    fs::copy(source / "Assets", root / "Assets", fs::copy_options::recursive);
    CHECK(fs::copy_file(source / "Orbit.fndoc", root / "Orbit.fndoc"));
    auto doc = ProjectLibrary::Text(root / "Orbit.fndoc");
    auto cooked = ProjectLibrary::Text(root / "Orbit.fscn");
    String error;
    SharedPtr<ProjectLibrary> library;
    SceneData scene, packed;
    DocumentHistory history;
    CHECK_MSG(LoadProjectDocument(doc.c_str(), scene, error, library, nullptr, std::atomic_bool{}), "{}", error);
    history.Reset(scene);
    Perform(history.Current(), packages, library.get());
    CHECK_MSG(CookDesktopScene(cooked.c_str(), history.Current(), error, library.get()), "{}", error);
    library.reset();
    fs::rename(root / "Assets", root / "Hidden");
    CHECK_MSG(LoadCookedScene(cooked.c_str(), packed, error), "{}", error);
    history.Reset(packed);
    Perform(history.Current(), packages, nullptr);
    fs::remove_all(root);
}
