#include <SDL3/SDL.h>
#include "../PlaySession.hpp"
#include "../ProjectLibrary.hpp"

using namespace Editor;
namespace fs = std::filesystem;

static std::string PlayTrail(DocumentImage const& scene, fs::path const& packages, ProjectLibrary* library)
{
    SceneData world;
    PlaySession game(world);
    std::string error;
    CHECK_MSG(game.Start(scene, {}, error, packages, library), "{}", error);
    CHECK(world.volumes.size() == 1 && world.volumes.front().density);
    auto const& mist = world.volumes.front();
    CHECK(mist.density->GetDepth() > 1 && mist.medium.densityScale > 0);
    auto mistWorld = world.nodes[mist.node].world;
    auto hold = [&](char const* key)
    {
        auto actions = game.Actions();
        auto action = std::ranges::find(actions, key, &PlaySession::Action::key);
        CHECK(action != actions.end());
        game.SetInput(size_t(action - actions.begin()), true, true);
    };
    auto tick = [&](int count)
    {
        for (int i = 0; i < count; ++i)
            CHECK_MSG(game.Advance(game.tickSeconds, false, error), "{}", error);
    };
    auto camera = [&] { return float3(world.nodes[world.cameras.front().node].world[3]); };
    auto start = camera();
    CHECK(world.constraints.size() == 1 && game.status.starts_with("0/3"));
    auto& aim = world.constraints.front();
    hold("W");
    hold("E");
    tick(24);
    CHECK(game.status.find("Walk") != std::string::npos && camera().z > start.z && aim.sampled && aim.weight > .5f);
    hold("R");
    tick(15);
    CHECK(game.status.find("Run") != std::string::npos);
    game.ClearInput();
    auto stopped = camera();
    tick(20);
    CHECK(camera() == stopped && aim.weight == 0 && game.status.find("Survey") != std::string::npos);

    for (int i = 0; i < 3; ++i)
    {
        hold("R");
        tick(180);
        game.ClearInput();
        auto atRing = camera();
        CHECK(atRing.z > stopped.z);
        CHECK(world.nodes[mist.node].world == mistWorld);
        stopped = atRing;
        // Time the key against the displayed world pose, independently of the Lua hint.
        auto offset = [&] { return std::abs(world.nodes[aim.target].world[3].y - .85f); };
        for (int t = 0; t < 90 && offset() < .3f; ++t)
            tick(1);
        hold("E");
        tick(1);
        CHECK(game.status.find("Miss") != std::string::npos);
        tick(60);
        CHECK(camera() == atRing && game.status.starts_with(std::to_string(i) + "/3"));
        game.ClearInput();
        for (int t = 0; t < 90 && offset() > .05f; ++t)
            tick(1);
        hold("E");
        tick(1);
        game.ClearInput();
        tick(40);
        CHECK(game.status.starts_with(std::to_string(i + 1) + "/3"));
    }
    auto result = game.status;
    CHECK(result.find("Best") != std::string::npos);
    hold("Space");
    tick(1);
    CHECK(camera() == start && game.status.starts_with("0/3") && aim.weight == 0);
    return result;
}

void TestFoxStage(fs::path const& source, fs::path const& packages, fs::path const& work)
{
    auto root = work / Format("fox-{}", SDL_GetTicksNS()).c_str();
    CHECK(fs::create_directory(root));
    fs::copy(source / "Assets", root / "Assets", fs::copy_options::recursive);
    CHECK(fs::copy_file(source / "FoxStage.fndoc", root / "FoxStage.fndoc"));
    auto doc = ProjectLibrary::Text(root / "FoxStage.fndoc");
    auto cooked = ProjectLibrary::Text(root / "FoxStage.fscn");
    String error;
    std::shared_ptr<ProjectLibrary> library;
    SceneData scene, packed;
    DocumentHistory history;
    CHECK_MSG(LoadProjectDocument(doc.c_str(), scene, error, library, nullptr, std::atomic_bool{}), "{}", error);
    history.Reset(scene);
    CHECK_MSG(CookDesktopScene(cooked.c_str(), history.Current(), error, library.get()), "{}", error);
    auto result = PlayTrail(history.Current(), packages, library.get());
    library.reset();
    fs::rename(root / "Assets", root / "Hidden");
    CHECK_MSG(LoadCookedScene(cooked.c_str(), packed, error), "{}", error);
    history.Reset(packed);
    CHECK(result == PlayTrail(history.Current(), packages, nullptr));
    fs::remove_all(root);
}
