#include <fstream>
#include <imgui_impl_sdl3.h>
#include "../Behaviour.hpp"
#include "../PlayInput.hpp"

using namespace Editor;
namespace fs = std::filesystem;

static void TestFrameInput()
{
    SceneData scene, world;
    scene.nodes.push_back({.documentID = 1});
    scene.order.push_back(0);
    scene.components.push_back({.owner = 1, .type = "LuaBehaviour", .scriptName = "Frame.lua", .scriptSource = R"(
        local g = require("foundation")
        return {
            start = function(self)
                g.bind_action("tap", "Space")
                self.frames, self.steps = 0, 0
            end,
            update = function(self, dt)
                self.frames = self.frames + 1
                local f = self.frames
                assert(math.abs(dt * 240 - ({1, 1, 6, 4})[f]) < 1e-6)
                assert(g.pressed("tap") == (f == 1))
                local x, y, wheel = g.pointer_delta()
                assert(x == ({2, 3, 0, 0})[f] and y == -x and wheel == x)
                g.set_status("frame " .. f)
            end,
            fixed_update = function(self, dt)
                self.steps = self.steps + 1
                assert(self.frames >= 3 and dt == 1/60)
                assert(g.pressed("tap") == (self.steps == 1) and not g.down("tap"))
                local x, y, wheel = g.pointer_delta()
                assert(x == (self.steps == 1 and 5 or 0) and y == -x and wheel == x)
            end,
            late_update = function(self)
                assert(g.pressed("tap") == (self.steps == 1))
                g.set_status("step " .. self.steps)
            end
        }
    )"});
    DocumentHistory history;
    history.Reset(scene);
    PlaySession game(world);
    String error;
    CHECK_MSG(game.Start(history.Current(), {}, error), "{}", error);
    game.SetInput(0, true, true);
    game.AddPointerDelta(2, -2, 2);
    CHECK_MSG(game.Advance(1. / 240, false, error), "{}", error);
    CHECK(game.status == "frame 1" && game.ticks == 0);
    game.SetInput(0, false, false);
    game.AddPointerDelta(3, -3, 3);
    CHECK_MSG(game.Advance(1. / 240, false, error), "{}", error);
    CHECK(game.status == "frame 2" && game.ticks == 0);
    CHECK_MSG(game.Advance(6. / 240, false, error), "{}", error);
    CHECK(game.status == "step 2" && game.ticks == 2);
    game.paused = true;
    game.AddPointerDelta(8, 0, 0);
    CHECK(game.Advance(.1, false, error) && game.status == "step 2");
    CHECK_MSG(game.Advance(0, true, error), "{}", error);
    CHECK(game.status == "step 3" && game.ticks == 3);
}

static void TestPhysicsInterpolation()
{
    SceneData scene, world;
    scene.nodes.push_back({.name = "Ball", .documentID = 1});
    scene.nodes.push_back({.name = "Child", .parent = 0, .rest = {.position = {0, 2, 0}}, .documentID = 2});
    scene.nodes.push_back({.name = "Eye", .documentID = 3});
    scene.order = {0, 1, 2};
    for (auto type : {"SphereCollider", "RigidBody"})
    {
        scene.components.push_back(PhysicsComponent(type));
        scene.components.back().owner = 1;
    }
    scene.components.push_back({.owner = 3, .type = "LuaBehaviour", .scriptName = "Follow.lua", .scriptSource = R"(
        local g = require("foundation")
        return {
            start = function(self)
                self.body = assert(g.body(1))
                g.interpolate_position(self.node, self.body)
                assert(not pcall(g.interpolate_position, 1, self.body))
                g.bind_action("reset", "R")
            end,
            update = function(self)
                local dx = g.pointer_delta()
                if dx ~= 0 then
                    local x,y,z = self.body:position()
                    g.set_local_pose(self.node,x,y+1,z,0,1,0,0)
                end
                if g.pressed("reset") then
                    self.body:reset()
                    assert(self.body:render_position() == 0 and g.position(1) == 0)
                end
            end,
            fixed_update = function(self)
                self.body:set_velocity(6,0,0)
            end,
            late_update = function(self)
                local x,y,z = self.body:position()
                assert(g.position(1) == x)
                g.set_local_pose(self.node,x,y+1,z)
                g.set_status(tostring(self.body:render_position()))
            end
        }
    )"});
    DocumentHistory history;
    history.Reset(scene);
    PlaySession game(world);
    String error;
    CHECK_MSG(game.Start(history.Current(), {}, error), "{}", error);
    auto advance = [&](double ticks)
    {
        CHECK_MSG(game.Advance(ticks * game.tickSeconds, false, error), "{}", error);
    };
    auto x = [&](int node) { return world.nodes[node].world[3].x; };
    auto check = [&](float expected)
    {
        auto body = world.nodes[0].world;
        auto eye = world.nodes[2].world;
        {
            PlaySession::RenderPose pose(&game);
            for (int i = 0; i < 3; ++i)
                CHECK(std::abs(x(i) - expected) < .00001f);
            CHECK(std::abs(world.nodes[1].world[3].y - world.nodes[0].world[3].y - 2) < .00001f);
            CHECK(world.nodes[2].world[2] == eye[2]);
        }
        CHECK(world.nodes[0].world == body && world.nodes[2].world == eye);
    };
    advance(1);
    float stride = x(0);
    CHECK(stride > .09f);
    check(0);
    game.needsPublish = false;
    advance(.25);
    CHECK(game.needsPublish && game.ticks == 1);
    check(.25f * stride);
    game.AddPointerDelta(1, 0, 0);
    advance(.25);
    CHECK(game.ticks == 1 && world.nodes[2].world[2].z < -.99f);
    check(.5f * stride);
    advance(3);
    CHECK(game.ticks == 4);
    check(3.5f * stride);
    CHECK(std::abs(std::atof(game.status.c_str()) - 3.5f * stride) < .00001);
    game.paused = true;
    advance(0);
    check(x(0));
    CHECK_MSG(game.Advance(0, true, error), "{}", error);
    check(x(0));
    game.paused = false;
    advance(.25);
    check(x(0));
    CHECK(game.SetBodyPose(0, {{20, 0, 0}, quat(float3(0))}, error));
    advance(.5);
    check(20 + .25f * stride);
    game.SetInput(0, true, true);
    advance(.25);
    PlaySession::RenderPose pose(&game);
    CHECK(x(0) == 0 && x(1) == 0);
}

static void TestPad()
{
    auto* window = SDL_CreateWindow("Controller test", 640, 360, SDL_WINDOW_HIDDEN);
    CHECK(window);
    ImGui::SetAllocatorFunctions([](size_t n, void*) { return std::malloc(n); }, [](void* p, void*) { std::free(p); });
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.ConfigInputTrickleEventQueue = false;
    CHECK(ImGui_ImplSDL3_InitForOther(window));
    SDL_VirtualJoystickDesc desc{};
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.name = "Foundation test controller";
    auto id = SDL_AttachVirtualJoystick(&desc);
    CHECK(id);
    auto* pad = SDL_OpenGamepad(id);
    CHECK(pad);
    auto* joystick = SDL_GetGamepadJoystick(pad);
    // Isolate this test from any physical devices on the build machine.
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_Manual, &pad, 1);
    SceneData scene, world;
    scene.nodes.push_back({.documentID = 1});
    scene.order.push_back(0);
    scene.components.push_back({.owner = 1, .type = "LuaBehaviour", .scriptName = "Controls.lua", .scriptSource = R"(
        local g = require("foundation")
        return {
            start = function(self)
                g.bind_action("jump", {"Space", "GamepadFaceDown"})
                g.bind_axis("steer", {negative="A",positive="D",axis="GamepadLeftX"})
                g.bind_axis("throttle", {axis="GamepadR2"})
                assert(not pcall(g.bind_action,"bad",{}))
                assert(not pcall(g.bind_action,"jump","F"))
                assert(not pcall(g.bind_axis,"bad",{}))
            end,
            fixed_update = function(self)
                if g.pressed("jump") then
                    assert(g.down("jump") and g.axis("steer") > .3 and g.axis("steer") < .7)
                    assert(g.axis("throttle") > .95)
                    g.set_status("jumped")
                end
            end
        }
    )"});
    DocumentHistory history;
    history.Reset(scene);
    PlaySession game(world);
    String error;
    CHECK_MSG(game.Start(history.Current(), {}, error), "{}", error);
    auto a = game.Actions();
    CHECK(a.size() == 3);
    String why;
    PlayInput keys[3];
    for (size_t i = 0; i < a.size(); ++i)
        CHECK_MSG(keys[i].Resolve(a[i], why), "{}", why);
    auto frame = [&]
    {
        SDL_Event event;
        while (SDL_PollEvent(&event))
            ImGui_ImplSDL3_ProcessEvent(&event);
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        for (size_t i = 0; i < a.size(); ++i)
            keys[i].Sample(game, i);
        ImGui::EndFrame();
    };
    frame();
    CHECK(SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_LEFTX, 20000));
    CHECK(SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 32767));
    CHECK(SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_SOUTH, true));
    frame();
    CHECK_MSG(a[0].down && a[0].pressed, "SDL button {}, ImGui button {}, axis {}, trigger {}",
              SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_SOUTH), ImGui::IsKeyDown(ImGuiKey_GamepadFaceDown),
              a[1].value, a[2].value);
    CHECK(game.Advance(0, false, error) && a[0].pressed);
    CHECK_MSG(game.Advance(game.tickSeconds, false, error), "{}", error);
    CHECK(!a[0].pressed && game.status == "jumped");
    io.AddKeyEvent(ImGuiKey_Space, true);
    io.AddKeyEvent(ImGuiKey_A, true);
    frame();
    CHECK(!a[0].pressed && a[0].down && a[1].value == -1);
    io.AddKeyEvent(ImGuiKey_A, false);
    io.AddKeyEvent(ImGuiKey_Space, false);
    CHECK(SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_LEFTX, 1000));
    frame();
    CHECK(a[1].value == 0);
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_Manual, nullptr, 0);
    SDL_CloseGamepad(pad);
    CHECK(SDL_DetachVirtualJoystick(id));
    frame();
    CHECK(!a[0].down && a[2].value == 0);
    game.ClearInput();
    for (auto& input : a)
        CHECK(input.value == 0 && !input.down && !input.pressed);
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyWindow(window);
}

static void TestAudio(fs::path const& work, fs::path const& source)
{
    auto capture = work / Format("audio-{}.raw", SDL_GetTicksNS()).c_str();
    CHECK(SDL_SetHint(SDL_HINT_AUDIO_DISK_OUTPUT_FILE, ProjectLibrary::Text(capture).c_str()));
    std::ifstream input(source, std::ios::binary);
    auto c = AudioComponent();
    c.owner = 1;
    c.audioName = "Impact.wav";
    c.audioBytes.assign(std::istreambuf_iterator<char>(input), {});
    CHECK(!c.audioBytes.empty());
    String why;
    CHECK(!Wave{}.Decode({c.audioBytes.data(), 8}, c.audioName, why));
    std::ranges::find(c.fields, "loop", &ScriptField::name)->boolean = true;
    std::ranges::find(c.fields, "play_on_start", &ScriptField::name)->boolean = true;
    {
        SceneData scene, world;
        scene.nodes.push_back({.documentID = 1});
        scene.order.push_back(0);
        scene.components.push_back(c);
        scene.components.push_back({.owner = 1, .type = "LuaBehaviour", .scriptName = "Audio.lua", .scriptSource = R"(
            local g = require("foundation")
            return {start=function(self)
                assert(not g.audio(999))
                local a = assert(g.audio(self.node))
                assert(a:is_playing())
                a:pause()
                assert(not a:is_playing())
                a:resume()
                assert(a:is_playing())
                a:stop()
                assert(not a:is_playing())
                assert(not pcall(a.set_volume,a,-1))
                assert(not pcall(a.set_pitch,a,0))
                a:set_volume(0.5)
                a:set_pitch(1.25)
                a:set_loop(true)
                a:play()
                a:play_one_shot()
                a:play_one_shot()
                self.audio = a
            end, fixed_update=function(self)
                assert(self.audio:is_playing())
                self.audio:set_loop(false)
            end}
        )"});
        DocumentHistory history;
        history.Reset(scene);
        PlaySession game(world);
        String error;
        CHECK_MSG(game.Start(history.Current(), {}, error), "{}", error);
        CHECK(StringView(SDL_GetCurrentAudioDriver()) == "disk");
        game.paused = true;
        CHECK(game.Advance(0, false, error));
        SDL_Delay(50);
        game.paused = false;
        CHECK(game.Advance(0, false, error));
        SDL_Delay(320);
        CHECK_MSG(game.Advance(game.tickSeconds, false, error), "{}", error);
    }
    std::ifstream raw(capture, std::ios::binary);
    Vector<char> data(std::istreambuf_iterator<char>(raw), {}, GLOBAL_ALLOC);
    CHECK(data.size() > 4096 && std::ranges::any_of(data, [](char ch) { return ch != 0; }));
    raw.close();
    CHECK(fs::remove(capture));

    CHECK(SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "dummy", SDL_HINT_OVERRIDE));
    {
        AudioWorld audio;
        CHECK(audio.Add(c, nullptr, why));
        CHECK(audio.Playing(c.owner));
        audio.Loop(c.owner, false);
        auto deadline = SDL_GetTicks() + 2000;
        while (audio.Playing(c.owner) && SDL_GetTicks() < deadline)
            SDL_Delay(10);
        audio.Update(false);
        CHECK(!audio.Playing(c.owner));
    }
    CHECK(SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "unavailable-test-driver", SDL_HINT_OVERRIDE));
    {
        AudioWorld silent;
        CHECK(silent.Add(c, nullptr, why));
        silent.Play(c.owner, true);
        CHECK(!silent.Playing(c.owner));
    }
}

void TestPlayDevices(fs::path const& work, fs::path const& source)
{
    CHECK(SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1"));
    CHECK(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD));
    TestFrameInput();
    TestPhysicsInterpolation();
    TestPad();
    TestAudio(work, source);
    SDL_Quit();
}
