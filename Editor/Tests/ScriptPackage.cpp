#include "../ScriptPackage.hpp"
#include "../Behaviour.hpp"
#include <Core/LogSink.hpp>
#include <SDL3/SDL.h>
#include <fstream>
#include "../PlaySession.hpp"

using namespace Editor;
namespace fs = std::filesystem;

static void TestArmature(ScriptPackage& scripts)
{
    SceneData scene;
    scene.nodes.push_back({.name = "Mesh"});
    scene.nodes.push_back({.name = "Hip", .joint = true});
    scene.nodes.push_back({.name = "Hip", .joint = true, .tag = "other"});
    scene.order = {0, 1, 2};
    auto& skin = scene.skins.emplace_back();
    skin.root = 1;
    skin.joints.push_back(1);
    skin.inverseBind.push_back(mat4(1));
    scene.meshes.push_back({.source = ConstructShared<Asset::Mesh>(GLOBAL_ALLOC), .node = 0, .skin = 0});
    DocumentHistory history;
    history.Reset(scene);
    ScriptContext ctx{scene, 1, 0};
    String error;
    auto eval = [&](const char* code) { return scripts.Evaluate(code, ctx, history, error); };
    CHECK(scene.meshes.front().detached);
    CHECK_MSG(eval(R"(
        ctx.document:edit("Bind armature", function(tx)
            local armature = tx:add_component(ctx.object, "Armature")
            assert(armature:get("root"))
            assert(not pcall(function() tx:set(armature, "root", ctx.object) end))
            tx:set(armature, "root", ctx.document:nodes("other")[1].object)
        end)
    )"),
              "{}", error);
    CHECK(scene.meshes.front().boundJoints == Vector<int>({2}, GLOBAL_ALLOC));
    CHECK(!eval(R"(
        ctx.document:edit("Discard", function(tx)
            tx:set(ctx.selection:component("Armature"), "root", nil)
            error("cancel")
        end)
    )"));
    CHECK(!scene.meshes.front().detached && scene.meshes.front().boundJoints.front() == 2);
    CHECK_MSG(eval(R"(
        ctx.document:edit("Unbind", function(tx)
            tx:set(ctx.selection:component("Armature"), "root", nil)
        end)
    )"),
              "{}", error);
    CHECK(scene.meshes.front().detached);
}

static void TestConsole(UniquePtr<ScriptPackage>& scripts, const char* entry)
{
    SceneData scene;
    scene.nodes.emplace_back();
    scene.order.push_back(0);
    scene.lights.push_back({0, {.flags = kGSLightTypePoint, .power = 4}});
    DocumentHistory history;
    history.Reset(scene);
    ScriptContext ctx{scene, 1, 0, TimelineTransport{0, 5, 0, false}};
    Vector<String> output(GLOBAL_ALLOC);
    Foundation_SetLogSink([](void* sink, LogLevel, const char*, double, const char* message)
                          { static_cast<Vector<String>*>(sink)->emplace_back(message); }, &output);
    String error;
    int root = -1;
    auto eval = [&](StringView code)
    {
        output.clear();
        error.clear();
        return scripts->Evaluate(code, ctx, history, error, &root);
    };
    CHECK(eval("6 * 7, nil, true") && output.size() == 1 && output[0].ends_with("42\tnil\ttrue"));
    CHECK(eval("local t = {}; for i=1,256 do t[i]=i end; return table.unpack(t)") && output.size() == 1 &&
          output[0].ends_with("255\t256"));
    CHECK(eval("value = require('settings').offset\nfunction triple(n) return n * 3 end") && output.empty());
    UniquePtr<ScriptPackage> scratch;
    CHECK_MSG(ScriptPackage::Load(scratch, nullptr, error), "{}", error);
    auto scratchEval = [&](StringView code)
    {
        output.clear();
        return scratch->Evaluate(code, ctx, history, error, &root);
    };
    CHECK(scratchEval("value, package.loaded.settings") && output.size() == 1 &&
          output[0] == "[Lua Anonymous] nil\tnil");
    CHECK(!scratchEval("require('settings')") && error.find("not found") != error.npos);
    CHECK(scratchEval(
        "value = 17; assert(require('foundation.editor')); return ctx.selection:component('Light'):get('power')"));
    CHECK(output.size() == 1 && output[0] == "[Lua Anonymous] 4.0");
    CHECK(eval("print('from console', value); return triple(value)") && output.size() == 2);
    CHECK(output[0].ends_with("from console\t3") && output[1].ends_with(" 9"));
    CHECK(!history.Modified());
    CHECK(eval("held = ctx.selection; light = ctx.selection:component('Light')"));
    CHECK(!eval("held:component('Light')") && error.find("expired") != error.npos);
    CHECK(!eval("local =") && error.find("Console:1:") != error.npos && root == -1);
    CHECK(!eval("ctx.document:edit('Discard', function(tx) tx:set(light, 'power', 8) end)\n"
                "ctx.services:find('timeline.transport', 1):seek(3)\nerror('failed test')"));
    CHECK(error.find("Console:3:") != error.npos && error.find("stack traceback") != error.npos);
    CHECK(!history.Modified() && ctx.transport->time == 0 && scene.lights[0].light.power == 4);
    ctx.readOnly = true;
    CHECK(eval("ctx.selection:component('Light'):get('power')") && output.back().ends_with(" 4.0"));
    CHECK(!eval("ctx.document:edit('Play edit', function(tx) tx:set(light, 'power', 99) end)") &&
          error.find("Stop Play") != error.npos && !history.Modified());
    ctx.readOnly = false;
    CHECK(eval("ctx.document:edit('Console light', function(tx) tx:set(light, 'power', triple(value)) end)"));
    CHECK(scene.lights[0].light.power == 9 && history.Step(false)->label == "Console light");
    CHECK(ApplyPropertyEdit(scene, *history.Step(false), false));
    history.Accept(false);
    CHECK(eval("ctx.selection:component('Light'):get('power')") && output.size() == 1 && output[0].ends_with(" 4.0"));
    CHECK(eval("ctx.document:edit('Create', function(tx) tx:create_node{name = 'Console node'} end)"));
    CHECK(root == 1 && scene.nodes[root].name == "Console node");
    CHECK_MSG(ScriptPackage::Load(scripts, entry, error), "{}", error);
    CHECK(eval("value") && output.size() == 1 && output[0].ends_with(" nil"));
    CHECK(scratchEval("value") && output.size() == 1 && output[0] == "[Lua Anonymous] 17");
    Foundation_SetLogSink(nullptr, nullptr);
}

static void TestComponentFields(ScriptPackage& scripts, const fs::path& folder)
{
    SceneData scene;
    scene.nodes.emplace_back();
    scene.order.push_back(0);
    scene.lights.push_back({0, {.flags = kGSLightTypePoint}});
    scene.clips.emplace_back().name = "Walk";
    auto mesh = ConstructShared<Asset::Mesh>(GLOBAL_ALLOC);
    mesh->vertices.resize(3);
    mesh->indices = {0, 1, 2};
    scene.meshes.push_back({.source = mesh, .node = 0});
    DocumentHistory history;
    history.Reset(scene);
    ScriptContext ctx{scene, 1, 0};
    String error;
    auto eval = [&](const char* source) { return scripts.Evaluate(source, ctx, history, error); };
    CHECK_MSG(eval(R"(
        ctx.document:edit("Attach", function(tx)
            saved = tx:add_component(ctx.object, "test.fields")
            tx:add_component(ctx.object, "Timeline")
            assert(not pcall(function() tx:add_component(ctx.object, "Timeline") end))
            assert(saved:get("amount") == 0 and saved:get("enabled") == false and saved:get("title") == "")
            assert(saved:get("mesh") == nil)
            tx:set(saved, "owner", ctx.object)
            tx:set(saved, "light", ctx.selection:component("Light"))
            tx:set(saved, "mesh", ctx.document:asset("Mesh", 1))
            tx:set(saved, "clip", ctx.document:asset("Clip", 1))
            tx:set(saved, "enabled", true)
            tx:set(saved, "title", "portrait")
            tx:set(saved, "amount", 0.125)
            assert(tx:get(saved, "mesh"):index() == 1)
            assert(not pcall(function() tx:set(saved, "amount", "1") end))
            assert(not pcall(function() tx:set(saved, "amount", 0/0) end))
            assert(not pcall(function() tx:set(saved, "clip", saved:get("mesh")) end))
            assert(not pcall(function() tx:add_component(ctx.object, "test.fields") end))
        end)
    )"),
              "{}", error);
    String diagnostic;
    auto path = ProjectLibrary::Text(folder / "fields.fndoc");
    CHECK(SaveDocumentFile(path.c_str(), history.Current(), diagnostic));
    CHECK(LoadDocumentFile(path.c_str(), scene, diagnostic));
    CHECK(scene.components.back().type == "Timeline" && scene.components.back().timeline.sequence != 0);
    history.Reset(scene);
    ++ctx.generation;
    CHECK(!eval("saved:get('amount')") && error.find("no longer") != error.npos);
    UniquePtr<ScriptPackage> anonymous;
    CHECK(ScriptPackage::Load(anonymous, nullptr, error));
    CHECK_MSG(anonymous->Evaluate(R"(
        local c = ctx.object:component("test.fields")
        assert(c:get("enabled") and c:get("title") == "portrait" and c:get("amount") == 0.125)
        assert(c:get("owner"):component("test.fields"):get("title") == "portrait")
        assert(c:get("mesh"):index() == 1 and c:get("clip"):index() == 1)
        assert(c:get("light"):get("power") == ctx.selection:component("Light"):get("power"))
        ctx.document:edit("Clear", function(tx) tx:set(c, "clip", nil) end)
        local target, message = c:get("clip")
        assert(target == nil and message:find("unbound Clip"))
    )",
                                  ctx, history, error),
              "{}", error);
    CHECK(ApplyPropertyEdit(scene, *history.Step(false), false));
    history.Accept(false);
    CHECK(!history.Modified() && eval("held = ctx.object:component('test.fields'):get('clip'); assert(held:index() == 1)"));
    scene.clips[0].issue = "Missing take";
    CHECK(eval("local c, msg = ctx.object:component('test.fields'):get('clip'); "
               "assert(not c and msg:find('missing Clip') and not ctx.document:asset('Clip', 1)); "
               "assert(not pcall(function() held:index() end))"));
    scene.clips[0].issue.clear();
    CHECK(eval("assert(held:index() == 1)"));
    CHECK(fs::remove(fs::u8path(path)));
}

static void TestPlay(DocumentImage const& rig, const char* editorEntry, fs::path const& folder)
{
    SceneData authored;
    CHECK(DecodeDocument(rig, authored));
    auto mesh = ConstructShared<Asset::Mesh>(GLOBAL_ALLOC);
    authored.meshes.emplace_back().source = mesh;
    DocumentHistory history;
    history.Reset(authored);
    // Rebind the rig's key to its fill light and leave an unsaved power edit and a redo entry.
    auto& fields = authored.components.front().fields;
    auto key = std::find_if(fields.begin(), fields.end(), [](auto const& f) { return f.name == "key"; });
    CHECK(key != fields.end());
    key->target = authored.lights[1].documentID;
    authored.lights[1].light.power = 120.f;
    CHECK(history.Commit(authored, "Change cue light", allFields));
    authored.lights[1].light.power = 90.f;
    CHECK(history.Commit(authored, "Adjust cue light", Fields(Section::Lights)));
    CHECK(ApplyPropertyEdit(authored, *history.Step(false), false));
    history.Accept(false);
    auto undo = history.Step(false), redo = history.Step(true);
    const auto entry = fs::u8path(editorEntry).parent_path() / "runtime.lua";
    String error;
    for (int run = 0; run < 2; ++run)
    {
        SceneData world;
        PlaySession play(world);
        CHECK_MSG(play.Start(history.Current(), {&entry, 1}, error), "{}", error);
        CHECK(play.world.meshes.front().source == mesh && play.world.lights[1].light.power == 120.f);
        CHECK(play.Actions().size() == 1 && play.Actions()[0].key == "Space" && play.ticks == 0);
        play.SetInput(0, true, true);
        play.paused = true;
        CHECK(play.Advance(.1, false, error) && play.ticks == 0);
        CHECK(play.Advance(.1, true, error) && play.ticks == 1 && play.world.lights[1].light.power == 118.f);
        play.paused = false;
        CHECK(play.Advance(2 * PlaySession::tickSeconds, false, error) && play.ticks == 3);
        CHECK(play.world.lights[1].light.power == 114.f && play.world.lights[0].light.power == authored.lights[0].light.power);
        CHECK(authored.lights[1].light.power == 120.f && history.Modified() && history.Step(false) == undo && history.Step(true) == redo);
    }
    const auto bad = folder / "play-error.lua";
    std::ofstream(bad) << "local f = require('foundation')\n"
                         "local lamp = f.bound_lights('trilight.rig','key')[1]\n"
                         "f.on_tick(function() lamp:set('power', 0); error('broken cue') end)";
    SceneData failingWorld;
    PlaySession failing(failingWorld);
    CHECK(failing.Start(history.Current(), {&bad, 1}, error));
    CHECK(!failing.Advance(PlaySession::tickSeconds, false, error) && error.find("broken cue") != error.npos);
    CHECK(authored.lights[1].light.power == 120.f && fs::remove(bad));
}

static void TestProjectModules(fs::path const& root)
{
    auto assets = root / "Source";
    CHECK(fs::create_directories(assets / "Modules/game"));
    std::ofstream(assets / "Modules/game/config.lua") << "return {initial = 5}";
    std::ofstream(assets / "Modules/game/state.lua")
        << "private = 42; return {config = require('game.config'), calls = 0}";
    std::ofstream(assets / "Modules/Unused.lua") << "error('unused module executed')";
    std::ofstream(assets / "Counter.lua") << R"(
        local state = require("game.state")
        local counter = { fields = { value = state.config.initial } }
        function counter:add()
            state.calls = state.calls + 1
            self.value = self.value + 1
        end
        return counter
    )";
    std::ofstream(assets / "Check.lua") << R"(
        local game = require("foundation")
        local state = require("game.state")
        assert(private == nil and not pcall(require, "../Counter") and not pcall(require, "Counter"))
        return {
            start = function(self)
                local nodes = game.find_nodes("target")
                assert(#nodes == 2 and nodes[1] == 2 and nodes[2] == 3)
                assert(game.get_component(self.node, "Check") == self and game.get_components(self.node)[1] == self)
                assert(game.get_component(999, "Check") == nil and #game.get_components(999) == 0)
                assert(not game.get_component(self.node, "Counter") and #game.find_components("Absent") == 0)
                local a = game.get_components(nodes[1], "Counter")
                local all = game.find_components("Counter")
                assert(#a == 2 and #all == 3 and a[1] == all[1] and a[2] == all[2] and a[1] ~= a[2])
                assert(game.get_component(nodes[1], "Counter") == a[1] and all[3].node == nodes[2])
                assert(state.calls == 0 and all[1].value == 5)
                a[1]:add()
            end,
            fixed_update = function(self)
                local all = game.find_components("Counter")
                assert(state.calls == 1 and all[1].value == 6 and all[2].value == 5)
                game.set_status("shared")
            end
        }
    )";
    String why;
    auto path = ProjectLibrary::Text(root / "Modules.fndoc");
    auto library = ProjectLibrary::Open(path.c_str(), "Source", false, why);
    CHECK_MSG(library, "{}", why);
    ScriptComponent invalid;
    CHECK(!MakeBehaviour(*library, library->At(assets / "Modules/game/config.lua")->id, invalid, why));
    CHECK(why.find("cannot be attached") != String::npos);
    why.clear();
    SceneData scene;
    scene.nodes.push_back({.documentID = 1});
    scene.nodes.push_back({.documentID = 2, .tag = "target"});
    scene.nodes.push_back({.documentID = 3, .tag = "target"});
    scene.order = {0, 1, 2};
    for (int owner : {1, 2, 2, 3})
    {
        auto asset = library->At(assets / (owner == 1 ? "Check.lua" : "Counter.lua"));
        auto& component = scene.components.emplace_back();
        CHECK_MSG(asset && MakeBehaviour(*library, asset->id, component, why), "{}", why);
        component.owner = owner;
    }
    DocumentHistory history;
    auto play = [&](SceneData& data, ProjectLibrary* project)
    {
        history.Reset(data);
        SceneData world;
        PlaySession game(world);
        String error;
        CHECK_MSG(game.Start(history.Current(), {}, error, {}, project), "{}", error);
        CHECK_MSG(game.Advance(game.tickSeconds, false, error), "{}", error);
        CHECK(game.status == "shared");
    };
    play(scene, library.get());
    play(scene, library.get());
    CHECK(!DescribeBehaviour("Broken.lua", "return require('game.missing')", invalid, why));
    CHECK(why.find("game.missing") != String::npos);
    why.clear();
    auto cooked = ProjectLibrary::Text(root / "Modules.fscn");
    CHECK_MSG(CookDesktopScene(cooked.c_str(), history.Current(), why, library.get()), "{}", why);
    fs::rename(assets, root / "Hidden");
    SceneData packed;
    CHECK_MSG(LoadCookedScene(cooked.c_str(), packed, why), "{}", why);
    CHECK(packed.modules.size() == 3);
    play(packed, nullptr);
    auto copy = ProjectLibrary::Open(path.c_str(), "Copy", true, why);
    CHECK_MSG(copy && copy->ImportEmbeddedAssets(packed, why), "{}", why);
    play(packed, copy.get());
    SceneData conflict;
    conflict.modules.push_back({"Modules/game/config.lua", "return {}"});
    CHECK(!copy->ImportEmbeddedAssets(conflict, why));
    play(packed, copy.get());
    for (auto name : {"Modules/../Bad.lua", "Modules/a.b.lua", "Modules/foundation.lua", "Modules/2.lua"})
    {
        conflict.modules[0].path = name;
        CHECK(!copy->ImportEmbeddedAssets(conflict, why));
    }
}

static void TestProjectBehaviours(fs::path const& root, ScriptPackage& scripts)
{
    auto path = ProjectLibrary::Text(root / "Marble.fndoc");
    String diagnostic;
    SharedPtr<ProjectLibrary> library;
    SceneData scene, second;
    CHECK_MSG(LoadProjectDocument(path.c_str(), scene, diagnostic, library, nullptr, std::atomic_bool{}), "{}", diagnostic);
    DocumentHistory history;
    history.Reset(scene);
    CHECK(DecodeDocument(history.Current(), second));
    size_t offset = scene.nodes.size();
    int ball = scene.meshes[1].node;
    auto pad = std::ranges::find_if(scene.nodes, [](auto& n) { return n.name == "Finish pad"; }) - scene.nodes.begin();
    auto controller = std::ranges::find_if(second.components, [](auto& c) { return c.type == "LuaBehaviour"; });
    std::ranges::find(controller->fields, "speed", &ScriptField::name)->number = 1;
    second.nodes[0].rest.position.x = 20;
    history.RemapForAppend(second);
    CHECK(scene.Append(std::move(second), -1));
    CHECK(history.Commit(scene, "Second course", allFields));
    ProjectAsset probe;
    String source = R"(local game=require("foundation")
local next_id=0
return {
    start=function(self) next_id=next_id+1 self.serial=next_id self.count=0 end,
    fixed_update=function(self) self.count=self.count+1 end,
    on_trigger_enter=function(self,other)
        assert(self.count>0)
        game.set_status("pad "..self.node.." instance "..self.serial.." ball "..other)
    end,
    on_trigger_exit=function(self,other) game.set_status("left "..self.node) end
})";
    CHECK(library->InstallScript("Probe.lua", source, probe, diagnostic));
    String error;
    for (int selected : {int(pad), int(pad), int(offset + pad)})
    {
        ScriptContext context{scene, 1, selected};
        context.library = library.get();
        auto command = Format("ctx.document:edit('Attach probe',function(tx) "
                              "assert(not pcall(function() tx:add_component(ctx.object,'SphereCollider') end)); "
                              "tx:add_component(ctx.object,'LuaBehaviour','{}') end)",
                              probe.id);
        CHECK_MSG(scripts.Evaluate(command.c_str(), context, history, error), "{}", error);
    }
    ScriptContext editor{scene, 1, int(pad)};
    editor.library = library.get();
    CHECK_MSG(scripts.Evaluate(R"(
        ctx.document:edit("Build collider",function(tx)
            local n=tx:create_node{name="Remote box", position={100,0,0}}
            local c=tx:add_component(n,"BoxCollider")
            assert(not pcall(function() tx:set(c,"width",-1) end))
            tx:set(c,"is_trigger",true)
            tx:set(tx:add_component(n,"RigidBody"),"motion","kinematic")
            local audio = tx:add_component(n, "AudioPlayer")
            assert(not pcall(function() tx:add_component(n, "AudioPlayer") end))
            assert(not pcall(function() tx:set(audio,"clip","not-a-WAV") end))
            assert(not pcall(function() tx:set(audio,"volume",2) end))
            tx:set(audio,"pitch",0.8)
            tx:set(audio,"loop",true)
        end)
    )",
                               editor, history, error),
              "{}", error);
    CHECK(SaveDocumentFile(path.c_str(), history.Current(), diagnostic, "Assets"));
    SceneData disk;
    CHECK_MSG(LoadDocumentFile(path.c_str(), disk, diagnostic), "{}", diagnostic);
    DocumentHistory saved;
    saved.Reset(disk);
    auto cookedPath = ProjectLibrary::Text(root / "Build.fscn");
    CHECK_MSG(CookDesktopScene(cookedPath.c_str(), saved.Current(), diagnostic, library.get()), "{}", diagnostic);
    for (bool cooked : {false, true})
    {
        SceneData packed, world;
        DocumentHistory snapshot;
        if (cooked)
        {
            fs::rename(root / "Assets", root / "Hidden");
            CHECK(LoadCookedScene(cookedPath.c_str(), packed, diagnostic));
            snapshot.Reset(packed);
        }
        PlaySession game(world);
        String error;
        CHECK_MSG(game.Start(cooked ? snapshot.Current() : saved.Current(), {}, error, {},
                             cooked ? nullptr : library.get()),
                  "{}", error);
        CHECK(game.Actions().size() == 3);
        auto actions = game.Actions();
        auto right = std::ranges::find(actions, "D", &PlaySession::Action::positive);
        CHECK(right != actions.end());
        game.SetAxis(size_t(right - actions.begin()), .75f);
        // The course camera stays fixed. The marble itself interpolates without a script binding.
        auto start = float3(world.nodes[ball].world[3]);
        CHECK_MSG(game.Advance(1.5 * game.tickSeconds, false, error), "{}", error);
        auto moved = float3(world.nodes[ball].world[3]);
        CHECK(moved.x > start.x);
        {
            PlaySession::RenderPose pose(&game);
            CHECK(length(float3(world.nodes[ball].world[3]) - mix(start, moved, .5f)) < .0001f);
        }
        CHECK_MSG(game.Advance(.5 * game.tickSeconds, false, error), "{}", error);
        for (int i = 2; i < 24; ++i)
            CHECK_MSG(game.Advance(game.tickSeconds, false, error), "{}", error);
        CHECK(world.nodes[ball].world[3].x + 20 > world.nodes[offset + ball].world[3].x + .4f);
        game.ClearInput();
        game.paused = true;
        auto teleport = [&](int which, float3 point)
        {
            CHECK(game.SetBodyPose(which, {point, quat(float3(0))}, error));
            CHECK_MSG(game.Advance(0, true, error), "{}", error);
        };
        teleport(ball, float3(world.nodes[pad].world[3]) + float3(0, .5f, 0));
        CHECK(game.status ==
              Format("pad {} instance 2 ball {}", world.nodes[pad].documentID, world.nodes[ball].documentID).c_str());
        teleport(ball, {-4, .6f, 3});
        CHECK(game.status == Format("left {}", world.nodes[pad].documentID).c_str());
        teleport(int(offset) + ball, float3(world.nodes[offset + pad].world[3]) + float3(0, .5f, 0));
        CHECK(game.status ==
              Format("pad {} instance 3 ball {}", world.nodes[offset + pad].documentID,
                     world.nodes[offset + ball].documentID)
                  .c_str());
    }
    fs::rename(root / "Hidden", root / "Assets");
    history.EmbedHistoricalAssets(*library);
    SceneData undoWorld;
    PlaySession undoPlay(undoWorld);
    CHECK_MSG(undoPlay.Start(history.Destination(false), {}, error), "{}", error);
    auto file = fs::u8path(library->Source(probe).c_str());
    fs::rename(file, file.parent_path() / "Renamed.lua");
    auto metaFile = file;
    metaFile += ".meta";
    fs::rename(metaFile, file.parent_path() / "Renamed.lua.meta");
    CHECK(library->Scan(diagnostic));
    std::ofstream(file.parent_path() / "Renamed.lua") << "return {start=function(self) error('edited source') end}";
    SceneData world;
    PlaySession edited(world);
    CHECK(!edited.Start(saved.Current(), {}, error, {}, library.get()));
    CHECK(error.find("Finish pad") != error.npos && error.find("edited source") != error.npos);
    fs::remove_all(root);
}

static void TestTriLight(const char* entry, const fs::path& folder, UniquePtr<ScriptPackage>& scripts)
{
    SceneData scene;
    scene.nodes.push_back({.name = "Subject parent", .rest = {.position = {4, 5, 6}, .scale = {2, 2, 2}}});
    scene.nodes.push_back({.name = "Tri-Light Rig", .parent = 0, .rest = {.position = {0, 3, 1}}, .origin = {1, 0, 0}});
    scene.order = {0, 1};
    scene.Evaluate(0);
    DocumentHistory history;
    history.Reset(scene);
    ScriptContext ctx{scene, 1, 1};
    String error;
    CHECK_MSG(ScriptPackage::Load(scripts, entry, error), "{}", error);
    CHECK(scripts->Panels().size() == 1 && !scripts->Panels()[0].open);
    CHECK(scripts->Commands()[0].addMenuLabel == "Tri-Light Rig" && scripts->Commands()[1].addMenuLabel.empty());
    Vector<PanelItem> items(GLOBAL_ALLOC);
    CHECK(scripts->Describe(0, ctx, items, error) && items.size() == 1 && items[0].command == 0);
    int root;
    CHECK_MSG(scripts->Run(0, ctx, history, error, &root), "{}", error);
    TestPlay(history.Current(), entry, folder);
    CHECK(root == 2 && scene.nodes[root].parent == -1 && scene.lights.size() == 3 && scene.order.size() == 6);
    CHECK(history.Step(false)->label == "Create Tri-Light Rig");
    auto id = scene.nodes[root].documentID;
    auto lightID = scene.lights.front().documentID;
    CHECK(id && lightID);
    CHECK(scripts->Inspectors().size() == 1);
    CHECK(scripts->DescribeInspector(0, ctx, items, error) && items.empty());
    auto inspect = [&](int node, size_t rows)
    {
        ctx.selected = node;
        CHECK_MSG(scripts->DescribeInspector(0, ctx, items, error), "{}", error);
        CHECK(items.size() == rows);
    };
    inspect(root, 11);
    CHECK(items[0].text == "Key power" && items[1].text == "Fill power" && items[2].text == "Rim power");
    for (size_t i = 0; i < 3; ++i)
        CHECK(items[i].power.Resolve(scene, ctx.generation) == &scene.lights[i]);
    ctx.transport = TimelineTransport{0, 3, 0, false};
    inspect(root, 12);
    int cue = items.back().command;
    CHECK(cue >= 0 && scripts->Commands()[cue].id == "trilight.preview_cue");
    auto* creation = history.Step(false);
    CHECK(scripts->Run(cue, ctx, history, error) && ctx.transport->playing && ctx.transport->time == 1.5f);
    CHECK(history.Step(false) == creation);
    ctx.transport.reset();
    auto firstLight = items[0].power;
    scene.Evaluate(0);
    auto pivot = float3(scene.nodes[1].OriginWorld()[3]);
    CHECK(pivot == float3(6, 11, 8) && scene.nodes[root].rest.position == pivot);
    Vector<GizmoLine> lines(GLOBAL_ALLOC);
    auto guides = [&](size_t count)
    {
        CHECK_MSG(scripts->BuildGizmos(ctx, lines, error), "{}", error);
        CHECK(lines.size() == count);
    };
    guides(3);
    for (size_t i = 0; i < 3; ++i)
    {
        const auto& light = scene.lights[i];
        const auto& n = scene.nodes[light.node];
        CHECK(n.parent == root && (light.light.flags & kGSLightTypeMask) == kGSLightTypeRect);
        CHECK(lines[i].a == float3(n.world[3]) && lines[i].b == pivot);
        CHECK(glm::dot(-glm::normalize(float3(n.world[2])), glm::normalize(pivot - lines[i].a)) > .9999f);
    }
    CHECK(lines[0].color != lines[1].color && scene.lights[0].light.power > scene.lights[1].light.power);
    auto restore = [&](bool redo)
    {
        SceneData next;
        CHECK(DecodeDocument(history.Destination(redo), next));
        scene = std::move(next);
        history.Accept(redo);
        scene.Evaluate(0);
    };
    restore(false);
    CHECK(!history.Modified() && !history.Step(false) && scene.lights.empty() && scene.nodes.size() == 2);
    guides(0);
    restore(true);
    CHECK(scene.nodes[root].documentID == id && scene.lights.front().documentID == lightID);
    guides(3);

    scene.nodes[root].rest.position.x += 3;
    scene.nodes[root].name = "Portrait";
    auto& key = scene.nodes[scene.lights[0].node];
    key.name = "Renamed key";
    key.rest.position.y += 2;
    scene.Evaluate(0);
    CHECK(history.Commit(scene, "Reposition", Fields(Section::Nodes)));
    guides(3);
    CHECK(lines[0].a == float3(key.world[3]) && lines[0].b == pivot + float3(3, 0, 0));
    inspect(root, 11);
    CHECK(items[3].text == "Distance" && items[3].distance);
    auto spacing = *items[3].distance;
    auto originalLines = lines;
    auto initialDistance = glm::length(lines[0].a - lines[0].b);
    CHECK(!spacing.disabled && spacing.targets.size() == 3 && std::abs(spacing.distance - initialDistance) < 1e-5f);
    CHECK(spacing.Apply(scene, initialDistance * .75f) && spacing.Apply(scene, spacing.distance));
    CHECK(!history.Commit(scene, "Set Distance", Fields(Section::Nodes)));
    CHECK(spacing.Apply(scene, initialDistance * 1.5f) && spacing.Apply(scene, initialDistance * 2));
    scene.Evaluate(0);
    guides(3);
    for (size_t i = 0; i < lines.size(); ++i)
    {
        CHECK(glm::length((lines[i].a - lines[i].b) - 2.f * (originalLines[i].a - originalLines[i].b)) < 1e-5f);
        CHECK(lines[i].b == originalLines[i].b);
    }
    CHECK(history.Commit(scene, "Set Distance", Fields(Section::Nodes)) && history.Step(false)->changes.size() == 3);
    restore(false);
    guides(3);
    CHECK(lines[0].a == originalLines[0].a);
    restore(true);
    inspect(root, 11);
    CHECK(std::abs(items[3].distance->distance - 2 * initialDistance) < 1e-5f);
    auto path = ProjectLibrary::Text(folder / "rig.fndoc");
    String diagnostic;
    CHECK_MSG(SaveDocumentFile(path.c_str(), history.Current(), diagnostic), "{}", diagnostic);
    SceneData reopened;
    CHECK_MSG(LoadDocumentFile(path.c_str(), reopened, diagnostic), "{}", diagnostic);
    scene = std::move(reopened);
    ++ctx.generation;
    CHECK(!firstLight.Resolve(scene, ctx.generation));
    history.Reset(scene);
    scene.Evaluate(0);
    CHECK_MSG(ScriptPackage::Load(scripts, entry, error), "{}", error);
    guides(3);
    inspect(root, 11);
    CHECK(std::abs(items[3].distance->distance - 2 * initialDistance) < 1e-5f);
    CHECK(scene.nodes[root].documentID == id && scene.lights[0].documentID == lightID);
    ctx.selected = -1;
    int second;
    CHECK_MSG(scripts->Run(0, ctx, history, error, &second), "{}", error);
    scene.Evaluate(0);
    guides(6);
    CHECK(second != root && scene.nodes[second].rest.position == float3(0));
    inspect(root, 11);
    CHECK(items[0].power.id == lightID);
    inspect(second, 11);
    CHECK(items[0].power.id == scene.lights[3].documentID);
    auto intensity = *items[4].lightGroup;
    auto type = *items[5].lightGroup;
    auto size = *items[6].lightGroup;
    CHECK(intensity.property == ScriptLightGroup::IntensityScale && type.property == ScriptLightGroup::Type &&
          size.property == ScriptLightGroup::Size);
    CHECK(intensity.Set(scene, ctx.generation, 0));
    CHECK(scene.lights[3].EffectivePower() == 0 && scene.lights[3].light.power == 250);
    CHECK(intensity.Set(scene, ctx.generation, 2));
    CHECK(scene.lights[3].EffectivePower() == 500 && scene.lights[4].EffectivePower() == 170 &&
          scene.lights[5].EffectivePower() == 340 && scene.lights[0].EffectivePower() == 250);
    CHECK(history.Commit(scene, "Set Intensity Scale", Fields(Section::Lights)) && history.Step(false)->changes.size() == 3);
    CHECK(ApplyPropertyEdit(scene, *history.Step(false), false));
    history.Accept(false);
    CHECK(scene.lights[3].intensityScale == 1 && scene.lights[5].EffectivePower() == 170);
    CHECK(ApplyPropertyEdit(scene, *history.Step(true), true));
    history.Accept(true);
    scene.lights[3].SetType(kGSLightTypeSpot);
    CHECK(history.Commit(scene, "Change key shape", Fields(Section::Lights)));
    CHECK(type.Read(scene, ctx.generation).mixed && size.Read(scene, ctx.generation).available);
    auto cone = scene.lights[3].light.params;
    CHECK(size.Set(scene, ctx.generation, 3.f, 0) && size.Set(scene, ctx.generation, .5f, 1));
    CHECK(scene.lights[3].light.params == cone && scene.lights[4].light.params.x == 3 &&
          scene.lights[5].light.params.y == .5f);
    CHECK(history.Commit(scene, "Set Size", Fields(Section::Lights)) && history.Step(false)->changes.size() == 2);
    CHECK(type.Set(scene, ctx.generation, kGSLightTypeDirectional));
    inspect(second, 10);
    CHECK(std::ranges::none_of(items, [](const PanelItem& item)
          { return item.lightGroup && item.lightGroup->property == ScriptLightGroup::Size; }));
    CHECK(history.Commit(scene, "Set Type", Fields(Section::Lights)));
    CHECK(ApplyPropertyEdit(scene, *history.Step(false), false));
    history.Accept(false);
    CHECK(type.Set(scene, ctx.generation, kGSLightTypeDisk) && !type.Read(scene, ctx.generation).mixed);
    CHECK(scene.lights[3].light.params.x == 1 && scene.lights[4].light.params.x == 3 &&
          scene.lights[5].light.params.y == .5f && size.Read(scene, ctx.generation, 1).mixed);
    CHECK(history.Commit(scene, "Set Type", Fields(Section::Lights)));
    CHECK(lines[0].b == scene.nodes[root].rest.position && lines[3].b == float3(0));
    auto eval = [&](const char* code) { return scripts->Evaluate(code, ctx, history, error); };
    CHECK_MSG(eval(R"(
        local rig = ctx.selection:component("trilight.rig")
        ctx.document:edit("Edit second rig", function(tx)
            tx:set(rig, "cue_time", 2.75)
            tx:set(rig:get("key"), "power", 19)
        end)
    )"),
              "{}", error);
    CHECK(history.Step(false)->changes.size() == 2);
    CHECK(ApplyPropertyEdit(scene, *history.Step(false), false));
    history.Accept(false);
    CHECK(eval("assert(ctx.selection:component('trilight.rig'):get('cue_time') == 1.5)"));
    CHECK(ApplyPropertyEdit(scene, *history.Step(true), true));
    history.Accept(true);
    CHECK_MSG(SaveDocumentFile(path.c_str(), history.Current(), diagnostic), "{}", diagnostic);
    CHECK_MSG(LoadDocumentFile(path.c_str(), scene, diagnostic), "{}", diagnostic);
    history.Reset(scene);
    ++ctx.generation;
    scene.Evaluate(0);
    inspect(second, 11);
    CHECK(items[0].power.Resolve(scene, ctx.generation)->light.power == 19);
    CHECK(scene.lights[3].EffectivePower() == 38 && scene.lights[4].light.params.x == 3 &&
          (scene.lights[5].light.flags & kGSLightTypeMask) == kGSLightTypeDisk);
    CHECK(items[7].component == scene.components[1].documentID && items[7].field == "cue_time");
    ctx.transport = TimelineTransport{0, 3, 0, false};
    CHECK(scripts->Run(cue, ctx, history, error) && ctx.transport->time == 2.75f);
    ctx.selected = root;
    CHECK(scripts->Run(cue, ctx, history, error) && ctx.transport->time == 1.5f);
    ctx.transport.reset();
    inspect(root, 11);
    CHECK(items[0].power.id == lightID && items[0].power.Resolve(scene, ctx.generation)->light.power == 250);

    SceneData appended;
    CHECK_MSG(LoadDocumentFile(path.c_str(), appended, diagnostic), "{}", diagnostic);
    history.RemapForAppend(appended);
    int base = int(scene.nodes.size());
    CHECK(scene.Append(std::move(appended)));
    CHECK(history.Commit(scene, "Append saved rigs", allFields));
    inspect(base + second, 11);
    CHECK(items[0].power.id == scene.lights[9].documentID && items[0].power.id != scene.lights[3].documentID);
    restore(false);
    ctx.selected = root;
    scene.nodes[root].visible = false;
    guides(3);
    scene.nodes[root].visible = true;
    scene.nodes[scene.lights[1].node].visible = false;
    guides(5);
    CHECK(scene.Reparent(scene.lights[0].node, 1));
    scene.Evaluate(0);
    guides(5);
    inspect(root, 11);
    CHECK(items[0].power.id == lightID);
    // The key is now under an external scaled parent. Move it in world space along with the two rig children.
    auto rebound = *items[3].distance;
    auto previousKey = float3(scene.nodes[scene.lights[0].node].world[3]);
    auto center = float3(scene.nodes[root].OriginWorld()[3]);
    auto otherKey = scene.nodes[scene.lights[3].node].rest.position;
    CHECK(rebound.Apply(scene, rebound.distance / 2));
    scene.Evaluate(0);
    CHECK(glm::length(float3(scene.nodes[scene.lights[0].node].world[3]) - (center + (previousKey - center) / 2.f)) < 1e-5f);
    CHECK(scene.nodes[scene.lights[3].node].rest.position == otherKey);
    CHECK(rebound.Apply(scene, rebound.distance));
    scene.Evaluate(0);
    Vector<GeometryHandle> geometry(GLOBAL_ALLOC);
    Vector<TextureHandle> textures(GLOBAL_ALLOC);
    scene.DeleteSubtree(second, geometry, textures);
    guides(2);
    CHECK(scene.components.size() == 1);
    scene.DeleteSubtree(scene.lights[0].node, geometry, textures);
    CHECK(history.Commit(scene, "Delete targets", allFields));
    guides(1);
    inspect(root, 10);
    CHECK(items[7].field == "key" && items[7].text == "Key light");
    CHECK(eval("local v,e = ctx.object:component('trilight.rig'):get('key'); "
               "assert(v == nil and e:find('trilight.rig.key',1,true) and e:find('missing Light',1,true))"));
    restore(false);
    inspect(root, 11);
    CHECK(items[0].power.id == lightID);
    restore(true);
    inspect(root, 10);
    CHECK(SaveDocumentFile(path.c_str(), history.Current(), diagnostic));
    CHECK(LoadDocumentFile(path.c_str(), scene, diagnostic));
    history.Reset(scene);
    scene.Evaluate(0);
    ++ctx.generation;
    CHECK(
        !eval("ctx.document:edit('Invalid', function(tx) "
              "local r=ctx.object:component('trilight.rig'); tx:set(r,'cue_time',9); tx:set(r,'key',ctx.object) end)"));
    CHECK(error.find("trilight.rig.key expects a live Light") != error.npos && !history.Modified());
    CHECK(eval("ctx.document:edit('Rebind',function(tx) local r=ctx.object:component('trilight.rig'); "
               "tx:set(r,'key',r:get('rim')) end)"));
    inspect(root, 11);
    CHECK(items[0].power.id == items[2].power.id);
    CHECK(items[3].distance->targets.size() == 2);
    CHECK(items[4].lightGroup->targets.size() == 2);
    // Tag-only rigs from versions 1/2 keep their original inspector and preview cue.
    scene.components.clear();
    inspect(root, 6);
    CHECK(items[0].text == "Fill power");
    CHECK(items[2].distance && items[2].distance->targets.size() == 2);
    CHECK(fs::remove(path));
}

void TestImmediateUI(const char* test, const char* example);
void TestTimeline(fs::path const& packages, const char* model);
void TestFoxStage(fs::path const& source, fs::path const& packages, fs::path const& work);

void TestOrbit(fs::path const& source, fs::path const& packages, fs::path const& work);
void TestSunspire(fs::path const& source, fs::path const& work);
void TestLightwell(fs::path const& source, fs::path const& work);
void TestPlayDevices(fs::path const& work, fs::path const& source);

int main(int argc, char** argv)
{
    if (argc == 5 && StringView(argv[1]) == "--project-behaviours")
    {
        auto source = fs::u8path(argv[2]), packages = fs::u8path(argv[3]);
        char uuid[40];
        auto folder = fs::u8path(argv[4]) / FUUID::Generate().Format(uuid, sizeof(uuid));
        CHECK(fs::create_directory(folder));
        fs::copy(source / "Assets", folder / "Assets", fs::copy_options::recursive);
        CHECK(fs::copy_file(source / "Marble.fndoc", folder / "Marble.fndoc"));
        UniquePtr<ScriptPackage> scripts;
        String error;
        auto entry = ProjectLibrary::Text(packages / "TriLight/editor.lua");
        CHECK_MSG(ScriptPackage::Load(scripts, entry.c_str(), error), "{}", error);
        TestProjectModules(folder / "Modules");
        TestProjectBehaviours(folder, *scripts);
        return 0;
    }
    if (argc == 5 && StringView(argv[1]) == "--orbit")
    {
        TestOrbit(fs::u8path(argv[2]), fs::u8path(argv[3]), fs::u8path(argv[4]));
        return 0;
    }
    if (argc == 4 && StringView(argv[1]) == "--sunspire")
    {
        TestSunspire(fs::u8path(argv[2]), fs::u8path(argv[3]));
        return 0;
    }
    if (argc == 4 && StringView(argv[1]) == "--lightwell")
    {
        TestLightwell(fs::u8path(argv[2]), fs::u8path(argv[3]));
        return 0;
    }
    if (argc == 4 && StringView(argv[1]) == "--devices")
    {
        TestPlayDevices(fs::u8path(argv[2]), fs::u8path(argv[3]));
        return 0;
    }
    if (argc == 5 && StringView(argv[1]) == "--fox-stage")
    {
        TestFoxStage(fs::u8path(argv[2]), fs::u8path(argv[3]), fs::u8path(argv[4]));
        return 0;
    }
    if (argc == 4 && StringView(argv[1]) == "--ui")
    {
        TestImmediateUI(argv[2], argv[3]);
        return 0;
    }
    if ((argc == 3 || argc == 4) && StringView(argv[1]) == "--timeline")
    {
        TestTimeline(fs::u8path(argv[2]), argc == 4 ? argv[3] : nullptr);
        return 0;
    }
    CHECK(argc == 4);
    auto folder = fs::u8path(argv[1]) / Format("lua-{}", SDL_GetTicksNS()).c_str();
    std::error_code ec;
    CHECK(fs::create_directory(folder, ec));
    auto entry = folder / "editor.lua";
    CHECK(fs::copy_file(fs::u8path(argv[2]), entry, ec));
    std::ofstream(folder / "settings.lua") << "return {offset = 3}";
    const auto bytes = entry.u8string();
    const char* path = reinterpret_cast<const char*>(bytes.c_str());

    SceneData scene;
    scene.nodes.emplace_back();
    scene.order.push_back(0);
    scene.lights.push_back({0, {.flags = kGSLightTypePoint, .power = 4}});
    DocumentHistory history;
    history.Reset(scene);
    ScriptContext ctx{scene, 1, 0};
    UniquePtr<ScriptPackage> scripts;
    String error;
    CHECK_MSG(ScriptPackage::Load(scripts, path, error), "{}", error);
    CHECK(scripts->Commands().size() == 7 && scripts->Panels().size() == 1);
    CHECK_MSG(scripts->Run(0, ctx, history, error), "{}", error);
    CHECK(scene.lights[0].light.power == 10 && history.Step(false)->label == "Raise");
    CHECK(ApplyPropertyEdit(scene, *history.Step(false), false));
    history.Accept(false);
    auto* redo = history.Step(true);
    CHECK(redo && !history.Modified() && scene.lights[0].light.power == 4);
    CHECK(!scripts->Run(1, ctx, history, error));
    CHECK(error.find("editor.lua:") != error.npos && error.find("intentional failure") != error.npos);
    CHECK(scene.lights[0].light.power == 4 && history.Step(true) == redo && !history.Modified());
    CHECK(scripts->Run(4, ctx, history, error) && history.Step(true) == redo && !history.Modified());
    CHECK(scene.nodes.size() == 1 && scene.order.size() == 1 && scene.lights.size() == 1);
    ctx.transport = TimelineTransport{2, 4, 3, true};
    CHECK(scripts->Run(5, ctx, history, error) && ctx.transport->time == 2 && !ctx.transport->playing);
    CHECK(!scripts->Run(6, ctx, history, error) && error.find("failed cue") != error.npos);
    CHECK(ctx.transport->time == 2 && !ctx.transport->playing && history.Step(true) == redo);
    Vector<PanelItem> inspectorItems(GLOBAL_ALLOC);
    scene.nodes[0].tag = "test";
    CHECK(!scripts->DescribeInspector(0, ctx, inspectorItems, error) && error.find("from a command") != error.npos);
    CHECK(inspectorItems.empty() && ctx.transport->time == 2 && !ctx.transport->playing);
    CHECK(scripts->DescribeInspector(0, ctx, inspectorItems, error) && inspectorItems.empty());
    scene.nodes[0].tag.clear();
    Vector<GizmoLine> lines(GLOBAL_ALLOC);
    CHECK(!scripts->BuildGizmos(ctx, lines, error) && error.find("bad_guide") != error.npos);
    CHECK(lines.size() == 2 && lines.front().a == float3(0) && lines.back().b == float3(1, 1, 0));
    CHECK(scripts->BuildGizmos(ctx, lines, error) && error.empty() && lines.size() == 2 && history.Step(true) == redo);
    CHECK(!scripts->Run(2, ctx, history, error) && error.find("expired") != error.npos);
    ++ctx.generation;
    CHECK(!scripts->Run(3, ctx, history, error) && error.find("no longer") != error.npos);
    Vector<PanelItem> items(GLOBAL_ALLOC);
    CHECK(!scripts->Describe(0, ctx, items, error) && items.empty() && history.Step(true) == redo);
    scripts->Panels()[0].open = true;
    auto* old = scripts.get();
    std::ofstream(entry)
        << "require('foundation.editor').command('temp', 'Temp', function() end)\nerror('load failed')";
    CHECK(!ScriptPackage::Load(scripts, path, error) && scripts.get() == old && scripts->Commands().size() == 7);
    CHECK(fs::copy_file(fs::u8path(argv[2]), entry, fs::copy_options::overwrite_existing, ec));
    CHECK_MSG(ScriptPackage::Load(scripts, path, error), "{}", error);
    CHECK(scripts.get() != old && scripts->Panels()[0].open && history.Step(true) == redo);
    CHECK(ApplyPropertyEdit(scene, *redo, true));
    history.Accept(true);
    CHECK(scene.lights[0].light.power == 10);

    TestArmature(*scripts);
    TestConsole(scripts, path);
    TestComponentFields(*scripts, folder);
    TestTriLight(argv[3], folder, scripts);
    CHECK(fs::remove(entry, ec));
    CHECK(fs::remove(folder / "settings.lua", ec));
    CHECK(fs::remove(folder, ec));
}
