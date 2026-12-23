#include <cmath>
#include "../PlayInput.hpp"
#include "../ProjectLibrary.hpp"

using namespace Editor;
namespace fs = std::filesystem;

static void Walk(const DocumentImage& scene, ProjectLibrary* library)
{
    SceneData world;
    PlaySession game(world);
    String error;
    CHECK_MSG(game.Start(scene, {}, error, {}, library), "{}", error);
    CHECK(game.viewOptions.autoExposure == true && game.viewOptions.captureMouse && game.viewOptions.realtimePT);
    auto checkBinding = [&](const char* name, ImGuiKey keyboard, ImGuiKey pad)
    {
        auto actions = game.Actions();
        auto action = std::ranges::find(actions, name, &PlaySession::Action::name);
        CHECK(action != actions.end());
        String why;
        PlayInput input;
        CHECK_MSG(input.Resolve(*action, why), "{}", why);
        CHECK(std::ranges::find(input.buttons, keyboard) != input.buttons.end());
        CHECK(std::ranges::find(input.buttons, pad) != input.buttons.end());
    };
    checkBinding("run", ImGuiKey_LeftShift, ImGuiKey_GamepadL3);
    checkBinding("jump", ImGuiKey_Space, ImGuiKey_GamepadFaceDown);
    checkBinding("interact", ImGuiKey_E, ImGuiKey_GamepadFaceLeft);
    checkBinding("light", ImGuiKey_F, ImGuiKey_GamepadFaceUp);
    checkBinding("guides", ImGuiKey_G, ImGuiKey_GamepadDpadUp);
    checkBinding("reset", ImGuiKey_R, ImGuiKey_GamepadBack);
    auto tick = [&](int count)
    {
        for (int i = 0; i < count; ++i)
            CHECK_MSG(game.Advance(game.tickSeconds, false, error), "{}", error);
    };
    auto input = [&](const char* name, float value = 1)
    {
        auto actions = game.Actions();
        auto action = std::ranges::find(actions, name, &PlaySession::Action::name);
        CHECK(action != actions.end());
        game.SetAxis(size_t(action - actions.begin()), value);
    };
    auto node = [&](const char* name)
    {
        auto n = std::ranges::find_if(world.nodes, [&](const auto& item) { return item.name == name; });
        CHECK(n != world.nodes.end());
        return int(n - world.nodes.begin());
    };
    auto position = [&](const char* name) { return float3(world.nodes[node(name)].world[3]); };
    tick(15);
    auto start = position("Eye");
    auto closed = position("Sliding roof");
    auto cube = position("Block 2");
    CHECK(world.lights.size() == 2 && world.lights[1].light.power == 0);
    // The first 240 Hz frame can turn the camera and toggle the light before Jolt steps.
    game.needsPublish = false;
    game.AddPointerDelta(80, 0, 0);
    input("light");
    CHECK_MSG(game.Advance(1. / 240, false, error), "{}", error);
    CHECK(game.ticks == 15 && game.needsPublish && world.nodes[node("Eye")].world[2].x < -.15f);
    CHECK(world.lights[1].light.power > 0);
    game.AddPointerDelta(-80, 0, 0);
    CHECK_MSG(game.Advance(3. / 240, false, error), "{}", error);
    CHECK(game.ticks == 16 && std::abs(world.nodes[node("Eye")].world[2].x) < .001f);
    CHECK(world.lights[1].light.power > 0);
    game.ClearInput();
    input("interact");
    tick(72);
    auto half = position("Sliding roof");
    CHECK(half.x > closed.x + 2 && half.x < closed.x + 3 && world.lights[1].light.power > 0);
    game.ClearInput();
    tick(80);
    CHECK(position("Sliding roof").x > closed.x + 5.3f && length(position("Eye") - start) < .05f);
    input("interact");
    tick(150);
    CHECK(length(position("Sliding roof") - closed) < .001f);
    game.ClearInput();
    input("jump");
    auto takeoff = position("Eye");
    tick(1);
    auto airborne = position("Eye");
    auto lightOffset = position("Hand light") - airborne;
    CHECK(airborne.y > takeoff.y + .05f);
    // At 240 Hz the camera and its flashlight should rise between physics steps.
    for (int frame = 1; frame < 4; ++frame)
    {
        CHECK_MSG(game.Advance(1. / 240, false, error), "{}", error);
        CHECK(position("Eye") == airborne);
        PlaySession::RenderPose pose(&game);
        auto eye = position("Eye");
        CHECK(length(eye - mix(takeoff, airborne, frame * .25f)) < .0001f);
        CHECK(length(eye - position("Walker") - float3(0, 1.23f, 0)) < .0001f);
        CHECK(length(position("Hand light") - eye - lightOffset) < .0001f);
    }
    CHECK_MSG(game.Advance(1. / 240, false, error), "{}", error);
    tick(18);
    CHECK(position("Eye").y > start.y + .65f);
    game.ClearInput();
    tick(60);
    game.AddPointerDelta(80, -30, 0);
    input("walk", -1);
    tick(90);
    CHECK(position("Eye").z < start.z - 2 && world.nodes[node("Eye")].world[2].x < -.1f);
    CHECK(length(position("Block 2") - cube) > .2f);
    game.ClearInput();
    input("reset");
    tick(10);
    CHECK(length(position("Eye") - start) < .05f && length(position("Block 2") - cube) < .05f);
    CHECK(world.lights[1].light.power == 0);
    game.ClearInput();
    auto aim = [&](const char* name)
    {
        // From the reset pose, yaw and pitch are both zero.
        auto delta = position(name) - position("Eye");
        game.AddPointerDelta(std::atan2(delta.x, -delta.z) / .0025f,
                             -std::atan2(delta.y, std::hypot(delta.x, delta.z)) / .0025f, 0);
        tick(1);
    };
    aim("Block 2");
    input("interact");
    tick(35);
    auto lifted = position("Block 2");
    CHECK(lifted.y > cube.y + .15f && lifted.z > cube.z + 1.4f && position("Sliding roof") == closed);
    game.ClearInput();
    game.AddPointerDelta(-80, -115, 0);
    input("strafe", -1);
    tick(32);
    auto carried = position("Block 2");
    CHECK(carried.x < lifted.x - 1 && carried.y > 1.1f);
    game.ClearInput();
    input("interact");
    tick(70);
    CHECK(position("Block 2").y < .55f && position("Sliding roof") == closed);
    game.ClearInput();
    input("reset");
    tick(15);
    game.ClearInput();
    aim("Block 1");
    input("interact");
    tick(30);
    CHECK(position("Block 1").y > .5f && position("Sliding roof") == closed);
    game.ClearInput();
    input("reset");
    tick(30);
    CHECK(position("Block 1").y < .5f && length(position("Block 2") - cube) < .05f);
    game.ClearInput();
    // The hall wall separates the blue gallery from Block 2, even though it is within reach.
    CHECK(game.SetBodyPose(node("Walker"), {{10.3f, .43f, 3.2f}, quat(float3(0))}, error));
    tick(2);
    aim("Block 2");
    input("interact");
    tick(30);
    CHECK(length(position("Block 2") - cube) < .05f);
    game.ClearInput();
    input("reset");
    tick(10);
    game.ClearInput();
    // Follow the central axis through the atrium, then try the shutter outside the hall.
    CHECK(game.SetBodyPose(node("Walker"), {{0, .43f, 1}, quat(float3(0))}, error));
    input("walk", -1);
    input("run");
    tick(85);
    CHECK(position("Eye").z < -5);
    game.ClearInput();
    input("interact");
    tick(30);
    CHECK(position("Sliding roof") == closed);
    game.ClearInput();
    // Pick up the atrium box and push it against the partition at x = 4.8.
    CHECK(game.SetBodyPose(node("Walker"), {{-.5f, .43f, -.65f}, quat(float3(0))}, error));
    tick(2);
    aim("Block 3");
    input("interact");
    tick(30);
    CHECK(position("Block 3").y > .7f);
    game.ClearInput();
    game.AddPointerDelta(0, -210, 0);
    input("strafe", -1);
    tick(28);
    game.ClearInput();
    input("walk", -1);
    tick(44);
    CHECK(position("Block 3").x > 3.5f && position("Block 3").x < 4.4f);
}

void TestLightwell(const fs::path& source, const fs::path& work)
{
    char uuid[40];
    auto root = work / Format("lightwell-{}", FUUID::Generate().Format(uuid, sizeof(uuid))).c_str();
    CHECK(fs::create_directory(root));
    fs::copy(source / "Assets", root / "Assets", fs::copy_options::recursive);
    CHECK(fs::copy_file(source / "Lightwell.fndoc", root / "Lightwell.fndoc"));
    auto doc = ProjectLibrary::Text(root / "Lightwell.fndoc");
    auto cooked = ProjectLibrary::Text(root / "Lightwell.fscn");
    String error;
    SharedPtr<ProjectLibrary> library;
    SceneData scene, packed;
    DocumentHistory history;
    CHECK_MSG(LoadProjectDocument(doc.c_str(), scene, error, library, nullptr, std::atomic_bool{}), "{}", error);
    history.Reset(scene);

    // Work on the test copy. Both objects still participate in the playable scene.
    auto roof = std::ranges::find_if(scene.instances, [&](auto& i) { return scene.nodes[i.node].name == "Sliding roof"; });
    auto hand = std::ranges::find_if(scene.lights, [&](auto& l) { return scene.nodes[l.node].name == "Hand light"; });
    CHECK(roof != scene.instances.end() && hand != scene.lights.end() && roof->contributeGI && hand->contributeGI);
    FProbeVolume field;
    auto initial = scene.ProbeSourceHash(field);
    auto initialLM = scene.BakeStamp(false);
    hand->contributeGI = false;
    CHECK(scene.ProbeSourceHash(field) != initial && scene.BakeStamp(false) != initialLM);
    auto noHand = scene.BakeStamp(false);
    for (auto& mesh : scene.instances)
        if (mesh.node == roof->node)
            mesh.contributeGI = false;
    CHECK(noHand != scene.BakeStamp(false));
    CHECK(history.Commit(scene, "Exclude dynamic objects", Fields(Section::Instances) | Fields(Section::Lights)));
    CHECK(ApplyPropertyEdit(scene, *history.Step(false), false));
    history.Accept(false);
    CHECK(hand->contributeGI && roof->contributeGI && scene.ProbeSourceHash(field) == initial);
    CHECK(ApplyPropertyEdit(scene, *history.Step(true), true));
    history.Accept(true);
    CHECK(!hand->contributeGI && !roof->contributeGI);
    auto lm = scene.BakeStamp(false), apv = scene.BakeStamp(true);
    field.sourceHash = scene.ProbeSourceHash(field);
    auto edited = scene;
    auto& light = edited.lights[hand - scene.lights.begin()];
    light.light.power += 10000;
    edited.nodes[light.node].world[3].x += 1;
    edited.nodes[roof->node].rest.position.y += 2;
    edited.nodes[roof->node].world[3].y += 2;
    CHECK(edited.MatchesProbeSource(field) && edited.BakeStamp(false) == lm && edited.BakeStamp(true) == apv);
    edited.nodes[roof->node].visible = false;
    edited.lights.erase(edited.lights.begin() + (hand - scene.lights.begin()));
    CHECK(edited.MatchesProbeSource(field) && edited.BakeStamp(false) == lm && edited.BakeStamp(true) == apv);
    edited.lights.front().light.power += 10;
    CHECK(!edited.MatchesProbeSource(field) && edited.BakeStamp(false) != lm && edited.BakeStamp(true) != apv);

    auto checkExclusions = [](SceneData const& data)
    {
        CHECK(std::ranges::count_if(data.instances, [&](auto& i)
            { return data.nodes[i.node].name == "Sliding roof" && !i.contributeGI; }) == 3);
        CHECK(std::ranges::any_of(data.lights, [&](auto& l)
            { return data.nodes[l.node].name == "Hand light" && !l.contributeGI; }));
    };
    CHECK_MSG(SaveDocumentFile(doc.c_str(), history.Current(), error, scene.assetFolder), "{}", error);
    SceneData reopened;
    SharedPtr<ProjectLibrary> saved;
    CHECK_MSG(LoadProjectDocument(doc.c_str(), reopened, error, saved, nullptr, std::atomic_bool{}), "{}", error);
    checkExclusions(reopened);
    saved.reset();
    CHECK_MSG(CookDesktopScene(cooked.c_str(), history.Current(), error, library.get()), "{}", error);
    Walk(history.Current(), library.get());
    library.reset();
    fs::rename(root / "Assets", root / "Hidden");
    CHECK_MSG(LoadCookedScene(cooked.c_str(), packed, error), "{}", error);
    checkExclusions(packed);
    history.Reset(packed);
    Walk(history.Current(), nullptr);
    fs::remove_all(root);
}
