#include "../PlayInput.hpp"
#include "../ProjectLibrary.hpp"

using namespace Editor;
namespace fs = std::filesystem;

static void WalkSunspire(const DocumentImage& snapshot, ProjectLibrary* library)
{
    String error;
    SceneData world;
    PlaySession play(world);
    CHECK_MSG(play.Start(snapshot, {}, error, {}, library), "{}", error);
    auto node = [&](const char* name) -> const Node&
    {
        auto it = std::ranges::find_if(world.nodes, [&](auto const& n) { return n.name == name; });
        CHECK(it != world.nodes.end());
        return *it;
    };
    auto input = [&](const char* name, float value = 1)
    {
        auto actions = play.Actions();
        auto it = std::ranges::find(actions, name, &PlaySession::Action::name);
        CHECK(it != actions.end());
        play.SetAxis(size_t(it - actions.begin()), value);
    };
    auto& hero = node("Courier");
    auto& camera = node("Chase");
    auto& pin = node("Thread 05-00");
    auto& hem = node("Thread 05-14");
    auto& anchor = node("Collar");
    auto tick = [&](int count)
    {
        for (int i = 0; i < count; ++i)
        {
            CHECK_MSG(play.Advance(play.tickSeconds, false, error), "{}", error);
            CHECK(distance(float3(pin.world[3]), float3(anchor.world * float4(pin.rest.position, 1))) < .001f);
            CHECK(distance(float3(hem.world[3]), float3(pin.world[3])) < 1.2f);
            CHECK(hem.pose.position.z >= 0);
        }
    };
    auto start = float3(hero.world[3]);
    auto eye = float3(camera.world[3]);
    tick(60);
    auto rest = hem.pose.position;
    auto cloth = std::ranges::find_if(world.meshes, [](auto const& m) { return m.skin >= 0; });
    CHECK(cloth != world.meshes.end() && cloth->PackSkin(world.skins[cloth->skin], world.nodes));
    input("walk", -1);
    tick(90);
    CHECK(hero.world[3].z < start.z - 2 && camera.world[3].z < eye.z - 2);
    CHECK(std::abs(node("footL").world[3].y - node("footR").world[3].y) > .05f);
    CHECK(hem.pose.position.z > rest.z + .08f && cloth->PackSkin(world.skins[cloth->skin], world.nodes));
    input("run");
    tick(55);
    CHECK(hero.world[3].z < start.z - 5);
    input("jump");
    tick(19);
    CHECK(hero.world[3].y > .7f);
    play.ClearInput();
    tick(70);
    CHECK(hero.world[3].y == 0);
    input("gust");
    play.AddPointerDelta(-180, 8, 0);
    tick(65);
    CHECK(hem.pose.position.z > rest.z + .35f && hem.pose.position.y > rest.y + .13f);
    CHECK(camera.world[3].x > 2);
    play.ClearInput();
    input("walk");
    tick(80);
    play.ClearInput();
    input("reset");
    tick(1);
    CHECK(distance(float3(hero.world[3]), start) < .001f && distance(float3(camera.world[3]), eye) < .001f);
    CHECK(distance(hem.pose.position, hem.rest.position) < .02f);
}

void TestSunspire(const fs::path& source, const fs::path& work)
{
    char uuid[40];
    auto root = work / Format("sunspire-{}", FUUID::Generate().Format(uuid, sizeof(uuid))).c_str();
    CHECK(fs::create_directory(root));
    fs::copy(source / "Assets", root / "Assets", fs::copy_options::recursive);
    CHECK(fs::copy_file(source / "Sunspire.fndoc", root / "Sunspire.fndoc"));
    auto doc = ProjectLibrary::Text(root / "Sunspire.fndoc");
    auto cooked = ProjectLibrary::Text(root / "Sunspire.fscn");
    String error;
    SharedPtr<ProjectLibrary> library;
    SceneData scene, packed;
    DocumentHistory history;
    CHECK_MSG(LoadProjectDocument(doc.c_str(), scene, error, library, nullptr, std::atomic_bool{}), "{}", error);
    history.Reset(scene);
    WalkSunspire(history.Current(), library.get());
    CHECK_MSG(CookDesktopScene(cooked.c_str(), history.Current(), error, library.get()), "{}", error);
    library.reset();
    fs::rename(root / "Assets", root / "Hidden");
    CHECK_MSG(LoadCookedScene(cooked.c_str(), packed, error), "{}", error);
    history.Reset(packed);
    WalkSunspire(history.Current(), nullptr);
    fs::remove_all(root);
}
