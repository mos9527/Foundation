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

static std::string PlayHollow(DocumentImage const& scene, fs::path const& packages, ProjectLibrary* library)
{
    SceneData world;
    PlaySession game(world);
    std::string error;
    CHECK_MSG(game.Start(scene, {}, error, packages, library), "{}", error);
    auto tick = [&](int count)
    {
        for (int i = 0; i < count; ++i)
            CHECK_MSG(game.Advance(game.tickSeconds, false, error), "{}", error);
    };
    auto hold = [&](char const* key)
    {
        auto actions = game.Actions();
        auto action = std::ranges::find(actions, key, &PlaySession::Action::key);
        CHECK(action != actions.end());
        game.SetInput(size_t(action - actions.begin()), true, true);
    };
    auto position = [&](char const* name)
    {
        auto node = std::ranges::find_if(world.nodes, [&](auto& n) { return n.name == name; });
        CHECK(node != world.nodes.end());
        return float3(node->world[3]);
    };
    auto fox = [&] { return position("Fox pivot"); };
    auto camera = [&] { return world.nodes[world.cameras.front().node].world; };
    auto spawn = fox();
    auto initial = camera();
    // Orbit on the first display frame. Catch-up ticks must not repeat either frame's input.
    game.AddPointerDelta(100, 10, 1);
    CHECK(game.Advance(game.tickSeconds * .5, false, error) && game.ticks == 0);
    CHECK(std::abs(camera()[2].x - std::sin(.6f) * std::cos(.36f)) < .001f);
    game.AddPointerDelta(100, 10, 1);
    CHECK(game.Advance(game.tickSeconds * 1.5, false, error));
    CHECK(fox() == spawn && std::abs(camera()[2].x - std::sin(1.2f) * std::cos(.41f)) < .001f);
    CHECK(length(float3(camera()[3]) - spawn) < length(float3(initial[3]) - spawn));
    hold("W");
    hold("LeftShift");
    tick(32);
    CHECK(fox().x < -1.8f && fox().z > spawn.z);
    game.ClearInput();
    hold("C");
    tick(1);
    CHECK(std::abs(camera()[2].y - initial[2].y) < .001f);
    game.ClearInput();
    hold("R");
    tick(1);
    game.ClearInput();
    CHECK(length(fox() - spawn) < .001f);

    int count = 0;
    for (auto name : {"Summit lantern", "Brook lantern", "Grove lantern"})
    {
        auto pad = position(name);
        auto delta = pad - fox();
        auto back = camera()[2];
        float turn = std::atan2(delta.x, delta.z) - std::atan2(-back.x, -back.z);
        game.AddPointerDelta(-turn / .006f, 0, 0);
        hold("W");
        auto distance = [&] { return std::hypot(fox().x - pad.x, fox().z - pad.z); };
        for (int i = 0; i < 300 && distance() > 1.34f; ++i)
            tick(1);
        CHECK(distance() <= 1.34f && game.status.starts_with(std::to_string(count) + "/3"));
        hold("Space");
        tick(23);
        CHECK_MSG(fox().y > 1 && distance() < .8f, "{}: height {}, distance {}", name, fox().y, distance());
        game.ClearInput();
        tick(50);
        CHECK(std::abs(fox().y - pad.y) < .001f);
        if (pad.y > .6f)
        {
            // The highest crystal needs a second jump from its plinth.
            CHECK(game.status.starts_with("0/3"));
            hold("Space");
            tick(50);
            game.ClearInput();
        }
        ++count;
        CHECK_MSG(game.status.starts_with(std::to_string(count) + "/3"), "{}", game.status);
    }
    auto result = game.status;
    tick(60);
    CHECK(game.status == result && result.find("Best") != std::string::npos);
    hold("R");
    tick(1);
    CHECK(game.status.starts_with("0/3") && length(fox() - spawn) < .001f);
    return result;
}

static void CheckProject(fs::path const& source, fs::path const& packages, fs::path const& work,
                         char const* filename, decltype(&PlayTrail) play)
{
    auto root = work / Format("fox-{}", SDL_GetTicksNS()).c_str();
    CHECK(fs::create_directory(root));
    fs::copy(source / "Assets", root / "Assets", fs::copy_options::recursive);
    CHECK(fs::copy_file(source / filename, root / filename));
    auto doc = ProjectLibrary::Text(root / filename);
    auto cooked = ProjectLibrary::Text(root / "FoxStage.fscn");
    String error;
    std::shared_ptr<ProjectLibrary> library;
    SceneData scene, packed;
    DocumentHistory history;
    CHECK_MSG(LoadProjectDocument(doc.c_str(), scene, error, library, nullptr, std::atomic_bool{}), "{}", error);
    history.Reset(scene);
    // Both original documents predate the optional selfShadowing field.
    CHECK(scene.volumes.size() == 1 && !scene.volumes.front().medium.selfShadowing);
    if (play == PlayTrail)
    {
        auto& mist = scene.volumes.front().medium;
        mist.selfShadowing = true;
        CHECK(history.Commit(scene, "Edit Volume", Fields(Section::Volumes)));
        CHECK(ApplyPropertyEdit(scene, *history.Step(false), false));
        history.Accept(false);
        CHECK(!mist.selfShadowing);
        CHECK(ApplyPropertyEdit(scene, *history.Step(true), true));
        history.Accept(true);
        CHECK(mist.selfShadowing);
        CHECK_MSG(SaveDocumentFile(doc.c_str(), history.Current(), error, "Assets"), "{}", error);
        SceneData reopened;
        CHECK_MSG(LoadProjectDocument(doc.c_str(), reopened, error, library, nullptr, std::atomic_bool{}), "{}", error);
        CHECK(reopened.volumes.front().medium.selfShadowing);
    }
    CHECK_MSG(CookDesktopScene(cooked.c_str(), history.Current(), error, library.get()), "{}", error);
    auto result = play(history.Current(), packages, library.get());
    library.reset();
    fs::rename(root / "Assets", root / "Hidden");
    CHECK_MSG(LoadCookedScene(cooked.c_str(), packed, error), "{}", error);
    CHECK(packed.volumes.front().medium.selfShadowing == (play == PlayTrail));
    history.Reset(packed);
    CHECK(result == play(history.Current(), packages, nullptr));
    fs::remove_all(root);
}

void TestFoxStage(fs::path const& source, fs::path const& packages, fs::path const& work)
{
    CheckProject(source, packages, work, "FoxStage.fndoc", PlayTrail);
    CheckProject(source, packages, work, "Hollow.fndoc", PlayHollow);
}
