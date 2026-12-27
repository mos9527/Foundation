#include <Asset/Importer/Gltf.hpp>
#include <SDL3/SDL.h>
#include <cstdlib>
#include <fstream>
#include <imgui_internal.h>
#include "../AssetDrag.hpp"
#include "../Behaviour.hpp"
#include "../PlaySession.hpp"
#include "../ProjectLibrary.hpp"
#include "../ScriptPackage.hpp"

using namespace Editor;
namespace fs = std::filesystem;

namespace
{
    SceneData Fixture()
    {
        SceneData scene;
        scene.nodes.push_back(
            {.name = "Root", .rest = {.position = {2, 0, 0}}, .animationTranslationOffset = {1, 0, 0}});
        scene.nodes.push_back({.name = "Joint",
                               .parent = 0,
                               .rest = {.position = {0, 1, 0}},
                               .animationRotationOffset = glm::angleAxis(.3f, float3(1, 0, 0)),
                               .animationScaleFactor = {2, 1, 1}});
        scene.order = {0, 1};
        auto& base = scene.clips.emplace_back();
        base.start = 2;
        base.end = 4;
        auto& move = base.channels.emplace_back();
        auto moveKeys = ConstructShared<ChannelKeys>(GLOBAL_ALLOC);
        moveKeys->times = {2, 4};
        moveKeys->values = {float4(4, 0, 0, 0), float4(12, 0, 0, 0)};
        move.keys = moveKeys;
        move.interpolation = Interpolation::Linear;
        auto& rotate = base.channels.emplace_back();
        rotate.node = 1;
        rotate.path = ChannelPath::Rotation;
        rotate.interpolation = Interpolation::Linear;
        auto rotateKeys = ConstructShared<ChannelKeys>(GLOBAL_ALLOC);
        rotateKeys->times = {2, 4};
        rotateKeys->values = {float4(0, 0, 0, 1), float4(0, 0, 1, 0)};
        rotate.keys = rotateKeys;
        auto& scale = base.channels.emplace_back();
        scale.node = 1;
        scale.path = ChannelPath::Scale;
        scale.interpolation = Interpolation::Cubic;
        auto scaleKeys = ConstructShared<ChannelKeys>(GLOBAL_ALLOC);
        scaleKeys->times = {2, 4};
        scaleKeys->values = {float4(0), float4(1), float4(1), float4(0), float4(3), float4(0)};
        scale.keys = scaleKeys;
        auto& overlay = scene.clips.emplace_back();
        overlay.start = 1;
        overlay.end = 2;
        auto& step = overlay.channels.emplace_back();
        auto stepKeys = ConstructShared<ChannelKeys>(GLOBAL_ALLOC);
        stepKeys->times = {1, 1.5f, 2};
        stepKeys->values = {float4(9, 0, 0, 0), float4(19, 0, 0, 0), float4(29, 0, 0, 0)};
        step.keys = stepKeys;
        step.interpolation = Interpolation::Step;
        auto& track = scene.tracks.emplace_back();
        track.strips.push_back({.start = 1, .end = 4, .clipStart = 2, .clipEnd = 4, .rate = 2, .influence = .5f});
        track.strips.push_back(
            {.clip = 1, .start = 1.5f, .end = 3.5f, .clipStart = 1, .clipEnd = 2, .influence = .25f, .cyclic = true});
        track.strips.push_back({.end = 5, .clipStart = 2, .clipEnd = 4, .influence = 0});
        track.strips.push_back({.end = 5, .clipStart = 2, .clipEnd = 2});
        auto& muted = scene.tracks.emplace_back();
        muted.mute = true;
        muted.strips.push_back({.clip = 1, .end = 5, .clipStart = 1, .clipEnd = 2});
        return scene;
    }

    void Compare(const SceneData& reference, const SceneData& result)
    {
        CHECK(reference.order == result.order);
        for (int i : reference.order)
        {
            auto& a = reference.nodes[i];
            auto& b = result.nodes[i];
            CHECK(a.pose.position == b.pose.position && a.pose.rotation == b.pose.rotation &&
                  a.pose.scale == b.pose.scale);
            CHECK(a.world == b.world);
        }
    }

    SceneData SharedSequence()
    {
        SceneData scene;
        auto keys = ConstructShared<ChannelKeys>(GLOBAL_ALLOC);
        keys->times = {0, 2};
        keys->values = {float4(0), float4(12, 0, 0, 0)};
        for (int i = 0; i < 2; ++i)
        {
            uint64_t owner = i + 1;
            scene.order.push_back(i);
            scene.nodes.push_back({.name = i ? "B" : "A", .documentID = owner});
            auto& clip = scene.clips.emplace_back();
            clip.name = "Open";
            clip.start = 0;
            clip.end = 2;
            clip.assetID = "doors";
            clip.part = "open";
            clip.targetRoot = owner;
            clip.documentID = 3 + i;
            clip.channels.push_back({.node = i, .interpolation = Interpolation::Linear, .keys = keys});
            auto& c = scene.components.emplace_back();
            c.owner = owner;
            c.documentID = i + 5;
            c.type = "Timeline";
            c.timeline.sequence = 7;
            c.timeline.bindOwner = true;
        }
        auto& track = scene.tracks.emplace_back();
        track.name = "Open";
        track.sequence = 7;
        track.strips.push_back({.clip = 0, .end = 2, .clipEnd = 2});
        return scene;
    }

    void CheckRigRouting()
    {
        auto scene = SharedSequence();
        scene.nodes.push_back({.name = "Hips", .parent = 0, .joint = true});
        scene.nodes.push_back({.name = "Hips", .parent = 1, .joint = true});
        scene.nodes.push_back({.name = "Camera"});
        scene.order = {0, 2, 1, 3, 4};
        for (int i = 0; i < 2; ++i)
        {
            auto& skin = scene.skins.emplace_back();
            skin.joints.push_back(i + 2);
            skin.inverseBind.push_back(mat4(1));
            scene.clips[i].channels[0].node = i + 2;
            scene.meshes.push_back({.source = ConstructShared<Asset::Mesh>(GLOBAL_ALLOC), .node = i, .skin = i});
        }
        auto& mixed = scene.clips.emplace_back();
        mixed.start = 0;
        mixed.end = 2;
        mixed.channels.push_back(scene.clips[0].channels[0]);
        mixed.channels.push_back(scene.clips[1].channels[0]);
        mixed.channels.push_back(mixed.channels[0]);
        mixed.channels.back().node = 4;
        DocumentHistory history;
        history.Reset(scene);
        scene.MigrateArmatures(true);
        scene.MigrateArmatures();
        CHECK(std::ranges::count(scene.components, "Animator", &ScriptComponent::type) == 2);
        CHECK(scene.AnimatorFor(2) == 0 && scene.AnimatorFor(3) == 1 && scene.AnimatorFor(4) == -1);
        CHECK(scene.AnimatorClip(1, 2) < 0);
        auto& body = scene.components[2];
        CHECK(body.armatureAnimator == 0);
        String error;
        CHECK(scene.BindArmature(body, scene.nodes[3].documentID, error));
        scene.ResolveArmatures();
        CHECK(body.armatureAnimator == 1);
        // A single Timeline strip crosses two independent rig mixers and a scene camera.
        ClipSample cue[]{{2, 2, .25f}}, gameplay[]{{0, 1, 1}};
        scene.SamplePose(cue, gameplay);
        CHECK(scene.nodes[2].pose.position.x == 7.5f && scene.nodes[3].pose.position.x == 3);
        CHECK(scene.nodes[4].pose.position.x == 3);
        std::erase_if(scene.components, [](auto& c) { return c.type == "Animator" && c.owner == 1; });
        history.Reset(scene);
        SceneData opened;
        CHECK(DecodeDocument(history.Current(), opened));
        opened.MigrateArmatures();
        CHECK(opened.AnimatorFor(2) == SceneData::missingAnimator && opened.AnimatorFor(3) == 1);
        opened.SamplePose(cue);
        CHECK(opened.nodes[2].pose.position.x == 0 && opened.nodes[3].pose.position.x == 3);
        CHECK(opened.nodes[4].pose.position.x == 3);
    }

    void CheckAnimators(const fs::path& packages)
    {
        auto scene = SharedSequence();
        scene.components.resize(1);
        scene.components.front().timeline.autoplay = false;
        scene.nodes[0].joint = scene.nodes[1].joint = true;
        scene.nodes.push_back(
            {.name = "Hand", .parent = 0, .rest = {.position = {1, 0, 0}}, .joint = true, .documentID = 9});
        scene.order = {0, 2, 1};
        auto& cue = scene.clips.emplace_back();
        cue.documentID = 8;
        cue.name = "Pose";
        cue.assetID = "doors";
        cue.part = "pose";
        cue.targetRoot = 1;
        cue.start = 1;
        cue.end = 3;
        auto keys = ConstructShared<ChannelKeys>(GLOBAL_ALLOC);
        keys->times = {1, 3};
        keys->values = {float4(30, 0, 0, 0), float4(30, 0, 0, 0)};
        cue.channels.push_back({.node = 0, .interpolation = Interpolation::Linear, .keys = keys});
        scene.tracks.front().strips[0] = {.clip = 2, .end = 1, .clipStart = 1, .clipEnd = 3};
        for (int i = 0; i < 2; ++i)
        {
            auto& c = scene.components.emplace_back(AnimatorComponent());
            c.owner = i + 1;
            c.fields[0].target = 3; // Both actors use A's take. B must resolve its own binding.
            c.fields.back().number = 1 + i;
        }
        String source = R"(
            local f = require("foundation")
            return {
                fields = {walk = {type="Clip"}, pose = {type="Clip"}, other = {type="Node"}, hand = {type="Node"}},
                start = function(self)
                    self.a, self.b = assert(f.animator(self.node)), assert(f.animator(self.other))
                    self.cue = assert(f.timeline(self.node))
                    self.joint = assert(self.a:bone(self.hand))
                    assert(not self.b:bone(self.hand) and not self.a:bone(self.other))
                    assert(not f.animator(123456) and self.a:playing() and self.a:loop())
                    assert(self.b:speed() == 2 and self.a:duration() == 2)
                    assert(not pcall(function() self.b:play(self.pose) end))
                    assert(not pcall(function() self.a:play(3) end))
                    assert(not pcall(function() self.a:speed(-1) end))
                    assert(not pcall(function() self.a:seek(0/0) end))
                    self.tick, self.late = 0, 0
                end,
                fixed_update = function(self, dt)
                    assert(self.tick == self.late)
                    self.tick = self.tick + 1
                    if self.tick == 1 then self.cue:play() end
                    if self.tick == 2 then self.cue:stop() end
                    if self.tick == 3 then self.a:pause() end
                    if self.tick == 4 then self.a:seek(.5) end
                    if self.tick == 5 then self.a:crossfade(self.pose, 2 * dt) end
                    if self.tick == 7 then
                        self.a:blend({{self.walk, 2}, {self.pose, 6}})
                        self.a:phase(.5)
                        assert(not pcall(function() self.a:blend({{self.pose, 0}}) end))
                        assert(self.a:time() == 1 and self.a:phase() == .5)
                    end
                    if self.tick == 8 then self.a:play() end
                    if self.tick == 9 then self.a:stop() end
                    if self.tick == 10 then
                        self.a:loop(false)
                        self.a:speed(2)
                        self.a:play(self.walk, .999)
                    end
                    if self.tick == 11 then
                        self.a:speed(0)
                        self.a:play(self.walk, .5)
                        self.a:crossfade(self.pose, 2 * dt)
                    end
                    if self.tick == 12 then self.a:crossfade(self.walk, 2 * dt) end
                end,
                late_update = function(self, dt)
                    self.late = self.tick
                    local x, y, z = self.joint:position()
                    if self.tick == 1 then assert(math.abs(self.a:time() - dt) < 1e-8 and x == 31) end
                    if self.tick == 2 then assert(math.abs(x - 1.2) < 1e-5 and y == 0 and z == 0) end
                    if self.tick == 10 then assert(not self.a:playing() and self.a:phase() == 1) end
                end
            }
        )";
        String why;
        auto& script = scene.components.emplace_back();
        CHECK_MSG(DescribeBehaviour("Drive.lua", source, script, why), "{}", why);
        script.owner = 1;
        script.scriptSource = source;
        for (auto& f : script.fields)
            f.target = f.name == "hand" ? 9 : f.name == "other" ? 2 : f.name == "pose" ? 8 : 3;
        DocumentHistory history;
        history.Reset(scene);
        String error;
        auto run = [&](DocumentImage const& image)
        {
            SceneData world;
            PlaySession play(world);
            CHECK_MSG(play.Start(image, {}, error, packages), "{}", error);
            play.paused = true;
            for (float x : {30.f, .2f, .2f, 3.f, 16.55f, 30.f, 24.f, 24.025f, 0.f, 12.f, 18.f, 9.f})
            {
                CHECK_MSG(play.Advance(0, true, error), "{}", error);
                CHECK_MSG(std::abs(world.nodes[0].pose.position.x - x) < .0001f, "tick {} expected {}, got {}",
                          play.ticks, x, world.nodes[0].pose.position.x);
                CHECK(std::abs(world.nodes[1].pose.position.x - .2f * play.ticks) < .0001f);
            }
        };
        run(history.Current());
        for (bool cooked : {false, true})
        {
            auto file = Format("animator-{}.{}", SDL_GetTicksNS(), cooked ? "fscn" : "fndoc");
            CHECK_MSG(cooked ? CookDesktopScene(file.c_str(), history.Current(), why)
                             : SaveDocumentFile(file.c_str(), history.Current(), why),
                      "{}", why);
            SceneData loaded;
            CHECK_MSG(cooked ? LoadCookedScene(file.c_str(), loaded, why) : LoadDocumentFile(file.c_str(), loaded, why),
                      "{}", why);
            CHECK(fs::remove(file.c_str()));
            DocumentHistory disk;
            disk.Reset(loaded);
            run(disk.Current());
        }
        scene.components.pop_back();
        scene.components.erase(scene.components.begin());
        scene.tracks.clear();
        history.Reset(scene);
        SceneData world;
        PlaySession play(world);
        CHECK_MSG(play.Start(history.Current(), {}, error), "{}", error);
        CHECK(play.Advance(PlaySession::tickSeconds, false, error));
        CHECK(std::abs(world.nodes[0].pose.position.x - .1f) < .0001f);
        CHECK(std::abs(world.nodes[1].pose.position.x - .2f) < .0001f);
        CHECK(!history.Commit(scene, "Gameplay", allFields));
    }

    void CheckPlayers(ScriptPackage& timeline, const fs::path& packages)
    {
        auto scene = SharedSequence();
        auto unplayed = SharedSequence();
        unplayed.components.clear();
        unplayed.tracks.clear();
        CHECK(!unplayed.AuditionOnOpen());
        scene.components[1].timeline.autoplay = false;
        scene.components[1].timeline.speed = 2;
        scene.components.push_back({.owner = 1,
                                    .type = "LuaBehaviour",
                                    .fields = Vector<ScriptField>(
                                        {{.name = "other", .type = ScriptFieldType::Node, .target = 2}}, GLOBAL_ALLOC),
                                    .scriptName = "Players.lua",
                                    .scriptSource = R"(
                local f = require("foundation")
                return {
                    start = function(self)
                        self.a, self.b = assert(f.timeline(self.node)), assert(f.timeline(self.other))
                        assert(self.a:playing() and not self.b:playing() and self.a:duration() == 2)
                        assert(not f.timeline(9999))
                        assert(not pcall(function() self.a:seek(0/0) end))
                        self.tick = 0
                    end,
                    fixed_update = function(self)
                        self.tick = self.tick + 1
                        if self.tick == 2 then self.b:play() end
                        if self.tick == 3 then self.a:pause() end
                        if self.tick == 4 then self.a:seek(1.5) end
                        if self.tick == 5 then self.a:stop() end
                        if self.tick == 6 then
                            assert(self.a:time() == 0 and not self.a:playing())
                            self.a:play()
                            self.b:pause()
                        end
                    end
                }
            )"});
        DocumentHistory history;
        history.Reset(scene);
        String error;
        auto run = [&](DocumentImage const& image)
        {
            SceneData world;
            PlaySession play(world);
            CHECK_MSG(play.Start(image, {}, error, packages), "{}", error);
            play.paused = true;
            auto step = [&](float a, float b)
            {
                CHECK_MSG(play.Advance(0, true, error), "{}", error);
                CHECK(std::abs(world.nodes[0].pose.position.x - a) < .00001f);
                CHECK(std::abs(world.nodes[1].pose.position.x - b) < .00001f);
            };
            CHECK(play.Advance(.1, false, error) && play.ticks == 0);
            step(.1f, 0);
            step(.2f, .2f);
            step(.2f, .4f);
            step(9, .6f);
            step(0, .8f);
            step(.1f, .8f);
        };
        run(history.Current());
        String why;
        for (bool cook : {false, true})
        {
            auto file = Format("players-{}.{}", SDL_GetTicksNS(), cook ? "fscn" : "fndoc");
            CHECK_MSG(cook ? CookDesktopScene(file.c_str(), history.Current(), why)
                           : SaveDocumentFile(file.c_str(), history.Current(), why),
                      "{}", why);
            SceneData restored;
            CHECK_MSG(cook ? LoadCookedScene(file.c_str(), restored, why)
                           : LoadDocumentFile(file.c_str(), restored, why),
                      "{}", why);
            CHECK(fs::remove(file.c_str()));
            CHECK(restored.components[1].timeline.sequence == 7 && restored.BoundClip(restored.components[1], 0) == 1);
            DocumentHistory disk;
            disk.Reset(restored);
            run(disk.Current());
            history.RemapForAppend(restored);
            CHECK(restored.components[1].timeline.sequence != 7);
            CHECK(restored.components[1].timeline.sequence == restored.tracks.front().sequence);
            CHECK(restored.components[0].owner == restored.nodes[0].documentID);
            CHECK(restored.BoundClip(restored.components[1], 0) == 1);
        }
        // Preview uses the same scheduler, with separate state and a deterministic blend order.
        TimelinePlayers preview;
        preview.Sync(scene, true);
        auto& a = preview.clocks.at(5);
        auto& b = preview.clocks.at(6);
        a.playing = b.playing = true;
        b.loop = true;
        auto evaluate = [&](double dt)
        {
            preview.Sync(scene, true);
            CHECK_MSG(timeline.EvaluateTimeline(scene, 0, -1, error, &preview, dt), "{}", error);
        };
        evaluate(1.25);
        CHECK(a.time == 1.25 && b.time == .5 && scene.nodes[0].pose.position.x == 7.5f &&
              scene.nodes[1].pose.position.x == 3);
        CHECK(!history.Commit(scene, "Preview", allFields));
        scene.components[1].timeline.offset = .75f;
        evaluate(0);
        CHECK(b.time == .75);
        scene.components[1].timeline.offset = .5f;
        scene.components[1].timeline.slots = {{3, 3}};
        evaluate(0);
        CHECK(scene.nodes[0].pose.position.x == 3 && scene.nodes[1].pose.position.x == 0);
        scene.components[0].timeline.priority = 1;
        evaluate(0);
        CHECK(scene.nodes[0].pose.position.x == 7.5f);
        b.contributing = false;
        a.contributing = false;
        evaluate(0);
        CHECK(scene.nodes[0].pose.position.x == 0);
        scene.components[1].timeline.slots.clear();
        scene.tracks.front().strips[0].rate = .5f;
        a.contributing = b.contributing = true;
        evaluate(0);
        CHECK(scene.nodes[0].pose.position.x == 3.75f && scene.nodes[1].pose.position.x == 1.5f);
        auto id = history.AllocateID();
        TimelineView view{.player = 6, .change = TimelineView::Change::Unique};
        CHECK(view.Apply(scene, id) && history.Commit(scene, "Make unique", allFields));
        CHECK(scene.tracks.size() == 2 && scene.tracks[1].sequence == id &&
              scene.components[1].timeline.sequence == id);
        CHECK(scene.tracks[1].strips[0].documentID != scene.tracks[0].strips[0].documentID);
        scene.tracks[1].strips[0].rate = 1;
        CHECK(scene.tracks[0].strips[0].rate == .5f);
        SceneData undo, redo;
        CHECK(DecodeDocument(history.Destination(false), undo) && undo.tracks.size() == 1);
        history.Accept(false);
        CHECK(DecodeDocument(history.Destination(true), redo) && redo.components[1].timeline.sequence == id);
        redo.components[1].timeline.slots = {{3, 0}};
        CHECK(!redo.BakeTimelineSlots(why));
    }

    void CheckEventsAndTracks(ScriptPackage& timeline, fs::path const& packages)
    {
        auto scene = SharedSequence();
        scene.clips.clear();
        scene.tracks.clear();
        scene.components[1].timeline.offset = .25f;
        scene.components[0].timeline.loop = true;
        for (int i = 0; i < 2; ++i)
        {
            auto& light = scene.lights.emplace_back();
            light.node = i;
            light.documentID = 8 + i;
            light.light.power = 17;
        }
        auto& fade = scene.tracks.emplace_back();
        fade.sequence = 7;
        fade.name = "Fade";
        fade.data.type = "foundation.light_fade";
        fade.data.end = 1;
        fade.data.parameters = {{"from", 10}, {"to", 90}};
        fade.data.bindings = {{5, 8}, {6, 9}};
        auto& events = scene.tracks.emplace_back();
        events.sequence = 7;
        events.name = "Events";
        events.data.type = "markers";
        events.data.markers = {{"end", 1}, {"start", 0}, {"a", .25f}, {"b", .25f}};
        DocumentHistory history;
        history.Reset(scene);
        String error;
        TimelinePlayers players;
        players.Sync(scene, true);
        auto& a = players.clocks.at(5);
        auto& b = players.clocks.at(6);
        auto evaluate = [&](double dt)
        { CHECK_MSG(timeline.EvaluateTimeline(scene, 0, -1, error, &players, dt), "{}", error); };
        a.playing = b.playing = true;
        evaluate(.5);
        CHECK(scene.lights[0].EffectivePower() == 50 && scene.lights[1].EffectivePower() == 70);
        CHECK(scene.lights[0].light.power == 17 && a.events.empty() && b.events.empty());
        a.Seek(.875);
        evaluate(0);
        CHECK(scene.lights[0].EffectivePower() == 80);
        a.Seek(.5);
        evaluate(0);
        CHECK(scene.lights[0].EffectivePower() == 50 && a.events.empty());
        CHECK(!history.Commit(scene, "Preview", allFields));
        players.Sync(scene, false);
        a.Seek(0);
        b.Seek(.25);
        evaluate(2.25);
        CHECK(a.time == .25 && b.time == 1 && !b.playing);
        CHECK(a.events == Vector<size_t>({1, 2, 3, 0, 1, 2, 3, 0, 1, 2}, GLOBAL_ALLOC));
        CHECK(b.events == Vector<size_t>({3}, GLOBAL_ALLOC));
        evaluate(.01);
        CHECK(a.events.empty() && b.events.empty());
        a.Seek(.75);
        evaluate(0);
        CHECK(a.events.empty());
        scene.tracks[0].data.bindings[0].target = 999;
        players.Sync(scene, true);
        evaluate(0);
        CHECK(scene.lights[0].EffectivePower() == 17 && scene.lights[1].EffectivePower() == 90);
        scene.tracks[0].data.bindings[0].target = 8;
        auto& unknown = scene.tracks.emplace_back();
        unknown.name = "Uninstalled";
        unknown.sequence = 7;
        unknown.data = scene.tracks[0].data;
        unknown.data.type = "other.package";
        unknown.data.parameters[0].value = 1234;
        scene.components.push_back(
            {.owner = 1, .type = "LuaBehaviour", .scriptName = "Markers.lua", .scriptSource = R"(
                local f = require("foundation")
                return {
                    start = function(self)
                        self.p = f.timeline(self.node)
                        self.tick = 0
                        self.p:seek(.24)
                        assert(not self.p:next_marker())
                        self.p:play()
                    end,
                    fixed_update = function(self)
                        self.tick = self.tick + 1
                        if self.tick == 2 then
                            local name, time = self.p:next_marker()
                            assert(name == "a" and time == .25 and self.p:next_marker() == "b")
                            self.p:seek(.1)
                            self.p:seek(.8)
                        end
                        assert(not self.p:next_marker())
                    end
                }
            )"});
        history.Reset(scene);
        String why;
        for (bool cook : {false, true})
        {
            auto file = Format("tracks-{}.{}", SDL_GetTicksNS(), cook ? "fscn" : "fndoc");
            CHECK_MSG(cook ? CookDesktopScene(file.c_str(), history.Current(), why)
                           : SaveDocumentFile(file.c_str(), history.Current(), why),
                      "{}", why);
            SceneData restored;
            CHECK_MSG(cook ? LoadCookedScene(file.c_str(), restored, why)
                           : LoadDocumentFile(file.c_str(), restored, why),
                      "{}", why);
            CHECK(fs::remove(file.c_str()));
            CHECK(restored.tracks[2].data.type == "other.package" &&
                  restored.tracks[2].data.parameters[0].value == 1234);
            CHECK(restored.tracks[0].data.Target(6) == 9 && restored.tracks[1].data.markers[3].name == "b");
            DocumentHistory disk;
            disk.Reset(restored);
            SceneData world;
            PlaySession play(world);
            CHECK_MSG(play.Start(disk.Current(), {}, error, packages), "{}", error);
            play.paused = true;
            for (int i = 0; i < 3; ++i)
                CHECK_MSG(play.Advance(0, true, error), "{}", error);
            CHECK(world.lights[0].EffectivePower() == 74);
            history.RemapForAppend(restored);
            CHECK(restored.tracks[0].data.Target(restored.components[1].documentID) == restored.lights[1].documentID);
        }
    }

    void CheckIK(ScriptPackage& editor)
    {
        SceneData scene;
        auto node = [&](const char* name, int parent, float3 p, bool joint = false)
        {
            int i = int(scene.nodes.size());
            scene.order.push_back(i);
            scene.nodes.push_back({.name = name,
                                   .parent = parent,
                                   .rest = {.position = p},
                                   .joint = joint,
                                   .documentID = uint64_t(i + 1)});
        };
        node("Rig", -1, float3(0));
        node("Upper", 0, float3(0), true);
        node("Elbow", 1, {1, 0, 0}, true);
        node("Hand", 2, {1, 0, 0}, true);
        node("Socket", 3, {.25f, 0, 0});
        node("Head", 0, {0, 2, 0}, true);
        node("Goal", -1, {1, 1, 0});
        node("Pole", -1, {0, 0, 1});
        node("Look", -1, {-1, 2, 0});
        node("Floor", -1, {0, -.5f, 0});
        scene.components.push_back(AnimatorComponent());
        scene.components.back().owner = 1;
        scene.components.push_back(PhysicsComponent("BoxCollider"));
        scene.components.back().owner = 10;
        DocumentHistory history;
        history.Reset(scene);
        ScriptContext ctx{scene, 19, 0};
        ObjectPicker picker;
        ctx.objectPicker = &picker;
        String error;
        CHECK_MSG(editor.Evaluate(R"(
            local s = ctx.object:mixer(true)
            assert(#s.bones==4 and s.bones[3].upper=="Upper")
            s.ik = {
                {name="Hand",joint=s.bones[3].id,target=s.nodes[7].id,pole=s.nodes[8].id,weight=1,axis=0},
                {name="Head",joint=s.bones[4].id,target=s.nodes[9].id,pole=0,weight=1,axis=1}
            }
            ctx.document:edit("IK",function(tx) tx:set_mixer(ctx.object,s) end)
        )",
                                  ctx, history, error),
                  "{}", error);
        CHECK(scene.constraints.size() == 2);
        auto frame = [&]
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos({0, 0});
            ImGui::SetNextWindowSize({760, 640});
            CHECK(ImGui::Begin("IK test"));
            CHECK_MSG(editor.DrawImmediate(0, ctx, history, error), "{}", error);
            ImGui::End();
            ImGui::Render();
        };
        frame();
        auto& io = ImGui::GetIO();
        auto& canvas = editor.Panels()[0].ui;
        io.AddMousePosEvent(12 + 205 * canvas.scale + 2 * ImGui::GetStyle().ItemSpacing.x, 35);
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
        frame();

        // Use the shipped panel's actual ID scopes. Delivery edits its draft while the rig remains selected.
        auto* window = ImGui::FindWindowByName("IK test");
        auto activatePicker = [&](const char* field)
        {
            auto id = ImHashStr(field, 0, window->GetID("ik1"));
            ImGui::ActivateItemByID(ImHashStr("##eyedropper", 0, id));
            frame();
            CHECK(picker.Active());
        };
        activatePicker("Tip joint");
        CHECK(picker.Allows(4) && !picker.Allows(3) && !picker.Allows(7));
        activatePicker("Target");
        CHECK(picker.Allows(9));
        picker.Submit(picker.ticket, ctx.generation, 9);
        frame();
        CHECK(!picker.ticket && ctx.selected == 0 && scene.components[0].mixer.constraints[0].target == 7);
        ImGui::ActivateItemByID(window->GetID("Apply"));
        frame();
        CHECK(scene.components[0].mixer.constraints[0].target == 9);
        activatePicker("Target");
        picker.Submit(picker.ticket, ctx.generation, 7);
        frame();
        ImGui::ActivateItemByID(window->GetID("Apply"));
        frame();
        CHECK(scene.components[0].mixer.constraints[0].target == 7);
        CHECK(!editor.Evaluate(R"(
            local s = ctx.object:mixer()
            s.ik[1].joint = s.bones[2].id
            ctx.document:edit("Bad chain",function(tx) tx:set_mixer(ctx.object,s) end)
        )",
                               ctx, history, error));
        ScriptHost preview;
        auto pos = [](const SceneData& data, int i) { return float3(data.nodes[i].world[3]); };
        auto near = [](float3 a, float3 b) { return length(a - b) < .0001f; };
        CHECK(preview.Evaluate(scene, 0, -1));
        CHECK(near(pos(scene, 3), {1, 1, 0}) && pos(scene, 2).z > .7f);
        CHECK(near(float3(scene.nodes[5].world[0]), {-1, 0, 0}));
        CHECK(near(pos(scene, 4), pos(scene, 3) + (pos(scene, 3) - pos(scene, 2)) * .25f));
        Vector<GizmoLine> lines(GLOBAL_ALLOC);
        CHECK_MSG(editor.BuildGizmos(ctx, lines, error), "{}", error);
        CHECK(lines.size() >= 13 && near(lines[3].b, pos(scene, 3)));
        ctx.selected = 9;
        CHECK(editor.BuildGizmos(ctx, lines, error) && lines.empty());
        ctx.selected = 0;
        auto other = scene;
        history.RemapForAppend(other);
        CHECK(other.components[0].mixer.constraints[0].target == other.nodes[6].documentID);
        CHECK(other.components[0].mixer.constraints[0].pole == other.nodes[7].documentID);
        CHECK(other.components[0].mixer.constraints[0].joint == other.nodes[3].documentID);
        // A rotated character under a nonuniform placement still reaches the world target.
        other.nodes[0].rest = {{5, 1, 2}, glm::angleAxis(glm::radians(90.f), float3(0, 0, 1)), {2, 3, 4}};
        other.nodes[6].rest.position = {2, 3, 2};
        other.ResolveArmatures();
        CHECK(preview.Evaluate(other, 0, -1) && near(pos(other, 3), pos(other, 6)));
        other.nodes[0].rest = {};
        other.nodes[3].rest.position = {.25f, 0, 0};
        other.nodes[6].rest.position = {0, 0, 0};
        CHECK(preview.Evaluate(other, 0, -1));
        CHECK(!other.constraints[0].reachable && std::abs(length(pos(other, 3)) - .75f) < .0001f);
        other.nodes[3].rest.position = {1, 0, 0};
        CHECK(preview.Evaluate(other, 0, -1) && near(pos(other, 3), {0, 0, 0}));
        other.nodes[3].rest.position = {0, 0, 0};
        CHECK(preview.Evaluate(other, 0, -1) && !other.constraints[0].sampled && near(pos(other, 3), {1, 0, 0}));
        String source = R"(
            local f=require("foundation")
            return {
                fields={upper={type="Node"},mid={type="Node"},tip={type="Node"},head={type="Node"},goal={type="Node"}},
                start=function(self)
                    local a=assert(f.animator(self.node))
                    self.reach=assert(a:ik("Hand"))
                    assert(not a:ik("unknown"))
                    self.look=assert(a:ik("Head"))
                    local top,mid,tip=a:bone(self.upper),a:bone(self.mid),a:bone(self.tip)
                    assert(not pcall(function() a:two_bone(top,tip,mid) end))
                    self.manual=a:two_bone(top,mid,tip)
                    self.aim=a:aim(a:bone(self.head),1,0,0)
                    assert(not pcall(function() self.aim:pole(self.goal) end))
                    assert(not pcall(function() self.reach:weight(1.2) end))
                    assert(not pcall(function() self.reach:target(0/0,0,0) end))
                    self.t=0
                end,
                late_update=function(self)
                    self.t=self.t+1
                    local x,y,z=f.position(self.tip)
                    assert(math.abs(x-2)<.0001 and y==0 and z==0)
                    local hx,hy,hz,nx,ny,nz,body,d=f.raycast(0,2,0,0,-1,0,3,"static")
                    assert(body==10 and math.abs(d-2)<.001 and ny>.99 and math.abs(hy)<.001)
                    assert(not f.raycast(0,2,0,0,-1,0,3,"moving"))
                    if self.t==1 then
                        assert(self.reach:reachable())
                        self.reach:target(4,0,0)
                    elseif self.t==2 then
                        assert(not self.reach:reachable())
                        self.reach:target(self.goal)
                        self.reach:pole(0,0,-1)
                        self.reach:weight(.5)
                    elseif self.t==9 then
                        self.reach:weight(0)
                        self.manual:target(f.position(self.goal))
                        self.manual:pole(0,0,-1)
                        self.look:weight(0)
                        self.aim:target(0,2,1)
                    elseif self.t==10 then
                        self.manual:target(nil)
                        self.aim:target(nil)
                    end
                end
            }
        )";
        String diagnostic;
        auto& script = scene.components.emplace_back();
        CHECK_MSG(DescribeBehaviour("Reach.lua", source, script, diagnostic), "{}", diagnostic);
        script.owner = 1;
        script.scriptSource = source;
        for (auto& field : script.fields)
            field.target = field.name == "upper" ? 2
                : field.name == "mid"            ? 3
                : field.name == "tip"            ? 4
                : field.name == "head"           ? 6
                                                 : 7;
        history.Reset(scene);
        auto run = [&](const DocumentImage& image)
        {
            SceneData world;
            PlaySession play(world);
            CHECK_MSG(play.Start(image, {}, error), "{}", error);
            CHECK(near(pos(world, 3), {1, 1, 0}));
            play.paused = true;
            float3 held{};
            for (int tick = 1; tick <= 10; ++tick)
            {
                CHECK_MSG(play.Advance(0, true, error), "{}", error);
                auto elbow = pos(world, 2), tip = pos(world, 3);
                CHECK(std::abs(length(elbow) - 1) < .0001f && std::abs(length(tip - elbow) - 1) < .0001f);
                if (tick == 1)
                    CHECK(near(tip, {2, 0, 0}) && !world.constraints[0].reachable);
                if (tick == 2)
                {
                    held = tip;
                    CHECK(elbow.z < 0 && !near(held, {2, 0, 0}) && !near(held, {1, 1, 0}));
                }
                if (tick >= 3 && tick <= 8)
                    CHECK(near(tip, held));
                if (tick == 9)
                    CHECK(near(tip, {1, 1, 0}) && elbow.z < -.7f && near(float3(world.nodes[5].world[0]), {0, 0, 1}));
                if (tick == 10)
                    CHECK(near(tip, {2, 0, 0}) && near(float3(world.nodes[5].world[0]), {1, 0, 0}));
            }
        };
        run(history.Current());
        for (bool cooked : {false, true})
        {
            auto path = Format("ik-{}.{}", SDL_GetTicksNS(), cooked ? "fscn" : "fndoc");
            CHECK_MSG(cooked ? CookDesktopScene(path.c_str(), history.Current(), diagnostic)
                             : SaveDocumentFile(path.c_str(), history.Current(), diagnostic),
                      "{}", diagnostic);
            SceneData loaded;
            CHECK_MSG(cooked ? LoadCookedScene(path.c_str(), loaded, diagnostic)
                             : LoadDocumentFile(path.c_str(), loaded, diagnostic),
                      "{}", diagnostic);
            CHECK(fs::remove(path.c_str()));
            DocumentHistory disk;
            disk.Reset(loaded);
            run(disk.Current());
        }
    }

    void CheckMixer(ScriptPackage& editor)
    {
        auto scene = Fixture();
        scene.tracks.clear();
        scene.nodes[0].documentID = 1;
        scene.nodes[1].joint = true;
        scene.nodes.push_back({.name = "Finger", .parent = 1, .joint = true});
        scene.order.push_back(2);
        auto& layer = scene.clips.emplace_back();
        layer.start = 2;
        layer.end = 4;
        for (int node : {1, 2})
        {
            layer.channels.push_back(scene.clips[0].channels[0]);
            layer.channels.back().node = node;
        }
        auto& animator = scene.components.emplace_back(AnimatorComponent());
        animator.owner = 1;
        DocumentHistory history;
        history.Reset(scene);
        ScriptContext ctx{scene, 1, 0};
        ObjectPicker picker;
        ctx.objectPicker = &picker;
        String error;
        auto eval = [&](const char* src) { return editor.Evaluate(src, ctx, history, error); };
        CHECK_MSG(eval(R"(
            local m = ctx.object:mixer()
            assert(#m.clips == 3 and #m.bones == 2 and #m.tree == 0)
            local a,b = m.clips[1].id, m.clips[2].id
            m.tree = {{parameter="Speed",value=.5},{clip=a},{parameter="Turn",value=.5},{clip=b},{clip=a}}
            m.layers = {{name="Reach",clip=m.clips[3].id,weight=.5,additive=true,first_frame=true,
                         mask={{bone=m.bones[1].id,weight=.5,children=true},{bone=m.bones[2].id,weight=0,children=false}}}}
            ctx.document:edit("Set mixer", function(tx) tx:set_mixer(ctx.object,m) end)
        )"),
                  "{}", error);
        CHECK(history.Modified() && animator.mixer.tree.size() == 5);
        CHECK(!eval(R"(
            local m = ctx.object:mixer()
            table.remove(m.tree)
            ctx.document:edit("Incomplete", function(tx) tx:set_mixer(ctx.object,m) end)
        )"));
        CHECK(!eval(R"(
            local m = ctx.object:mixer()
            m.layers[1].mask[2].bone = m.bones[1].id
            ctx.document:edit("Repeated joint", function(tx) tx:set_mixer(ctx.object,m) end)
        )"));
        CHECK(!eval(R"(
            ctx.document:edit("Rollback", function(tx) tx:set_mixer(ctx.object,{tree={},layers={}}) end)
            error("cancel")
        )"));
        CHECK(animator.mixer.tree.size() == 5 && animator.mixer.layers.size() == 1);
        SceneData undo;
        CHECK(DecodeDocument(history.Destination(false), undo) && undo.components[0].mixer.tree.empty());
        auto copy = scene;
        history.RemapForAppend(copy);
        CHECK(copy.components[0].mixer.layers[0].mask[1].bone == copy.nodes[2].documentID);
        CHECK(copy.components[0].mixer.tree[1].clip == copy.clips[0].documentID);
        CHECK(copy.components[0].mixer.layers[0].clip == copy.clips[2].documentID);

        // Draw the shipped Lua graph and exercise selection and the layers tab in a real ImGui frame.
        auto& io = ImGui::GetIO();
        auto frame = [&]
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos({0, 0});
            ImGui::SetNextWindowSize({760, 640});
            CHECK(ImGui::Begin("Mixer test"));
            CHECK_MSG(editor.DrawImmediate(0, ctx, history, error), "{}", error);
            ImGui::End();
            ImGui::Render();
        };
        frame();
        auto& canvas = editor.Panels()[0].ui;
        CHECK(canvas.width > 0 && canvas.height > 0);
        auto click = [&](float x, float y)
        {
            io.AddMousePosEvent(x, y);
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMouseButtonEvent(0, false);
            frame();
        };
        click(canvas.x + canvas.width * .5f * canvas.scale, canvas.y + canvas.height * .75f * canvas.scale);
        click(140, 35);
        ctx.readOnly = true;
        frame();
        ctx.readOnly = false;

        auto& script = scene.components.emplace_back();
        String why;
        String source = R"(
            local f = require("foundation")
            return {
                fields = {joint={type="Node"},finger={type="Node"},clip={type="Clip"}},
                start = function(self)
                    self.a = assert(f.animator(self.node))
                    self.parent = self.a:bone(self.joint)
                    self.child = self.a:bone(self.finger)
                    assert(self.a:parameter("Speed")==.5 and self.a:layer("Reach")==.5)
                    assert(not pcall(function() self.a:parameter("Speed",2) end))
                    assert(not pcall(function() self.a:layer("Unknown",0) end))
                    self.a:phase(.5)
                    self.tick = 0
                end,
                fixed_update = function(self)
                    self.tick = self.tick + 1
                    if self.tick == 1 then
                        self.a:parameter("Speed",1)
                        self.a:mask("Reach", self.parent, 1, true)
                        self.a:mask("Reach", self.child, nil)
                    elseif self.tick == 2 then
                        self.a:mask("Reach", self.parent, 1, false)
                        self.a:layer("Reach",.25)
                        self.a:play(self.clip,.5)
                        self.a:phase(.5)
                    elseif self.tick == 3 then
                        self.a:tree()
                        self.a:phase(.5)
                        self.a:layer("Reach",0)
                    end
                end
            }
        )";
        CHECK_MSG(DescribeBehaviour("Mix.lua", source, script, why), "{}", why);
        script.owner = 1;
        script.scriptSource = source;
        for (auto& field : script.fields)
            field.target = field.name == "clip" ? scene.clips[0].documentID
                                                : scene.nodes[field.name == "joint" ? 1 : 2].documentID;
        history.Reset(scene);
        auto run = [&](const DocumentImage& image)
        {
            SceneData world;
            PlaySession play(world);
            CHECK_MSG(play.Start(image, {}, error), "{}", error);
            play.paused = true;
            auto check = [&](float x, float joint, float child)
            {
                CHECK_MSG(std::abs(world.nodes[0].pose.position.x - x) < .0001f, "expected {}, got {}", x,
                          world.nodes[0].pose.position.x);
                CHECK(std::abs(world.nodes[1].pose.position.x - joint) < .0001f);
                CHECK(std::abs(world.nodes[2].pose.position.x - child) < .0001f);
            };
            check(11.75f, 1, 0);
            CHECK_MSG(play.Advance(0, true, error), "{}", error);
            check(14.5f, 2, 2);
            CHECK_MSG(play.Advance(0, true, error), "{}", error);
            check(9, 1, 0);
            CHECK_MSG(play.Advance(0, true, error), "{}", error);
            check(14.5f, 0, 0);
        };
        run(history.Current());
        for (bool cooked : {false, true})
        {
            auto path = Format("mixer-{}.{}", SDL_GetTicksNS(), cooked ? "fscn" : "fndoc");
            CHECK_MSG(cooked ? CookDesktopScene(path.c_str(), history.Current(), why)
                             : SaveDocumentFile(path.c_str(), history.Current(), why),
                      "{}", why);
            SceneData loaded;
            CHECK_MSG(cooked ? LoadCookedScene(path.c_str(), loaded, why) : LoadDocumentFile(path.c_str(), loaded, why),
                      "{}", why);
            CHECK(fs::remove(path.c_str()));
            DocumentHistory disk;
            disk.Reset(loaded);
            run(disk.Current());
        }
        // Override and additive layers are ordered. Timeline still has final say.
        using Mode = ClipSample::Mode;
        ClipSample samples[]{{0, 3, 1}, {2, 3, .5f, Mode::Override}, {2, 3, .5f, Mode::Additive}};
        scene.SamplePose({}, samples);
        CHECK(scene.nodes[1].pose.position.x == 8 && scene.nodes[2].pose.position.x == 8);
        ClipSample cue[]{{2, 2, 1}};
        scene.SamplePose(cue, samples);
        CHECK(scene.nodes[1].pose.position.x == 4 && scene.nodes[2].pose.position.x == 4);
        ClipSample add[]{{0, 3, .5f, Mode::FromFirst}};
        scene.SamplePose({}, add);
        // The cubic scale has a nonzero outgoing tangent. Its midpoint is 2.25 before the pivot factor.
        CHECK(std::abs(scene.nodes[1].pose.scale.x - 2.25f) < .0001f);
        auto expected = glm::angleAxis(glm::radians(45.f), float3(0, 0, 1));
        CHECK(std::abs(glm::dot(scene.nodes[1].pose.rotation, expected)) > .99999f);
    }

    void CheckPanels(ScriptPackage& timeline, ScriptPackage& mixer)
    {
        ImGui::SetAllocatorFunctions([](size_t size, void*) { return std::malloc(size); },
                                     [](void* p, void*) { std::free(p); });
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = {1200, 680};
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        io.ConfigInputTrickleEventQueue = false;
        auto scene = Fixture();
        scene.tracks.resize(1);
        scene.tracks.front().strips.resize(1);
        scene.tracks.front().strips.front().cyclic = true;
        DocumentHistory history;
        history.Reset(scene);
        ScriptContext ctx{scene, 1, -1, TimelineTransport{0, 4, 0, false}};
        auto panels = timeline.Panels();
        auto index = [&](PanelMount mount)
        {
            auto it = std::ranges::find(panels, mount, &ScriptPanel::mount);
            CHECK(it != panels.end());
            return size_t(it - panels.begin());
        };
        auto tracks = index(PanelMount::Timeline);
        auto properties = index(PanelMount::AnimationProperties);
        auto& canvas = panels[tracks].ui;
        TimelineView view;
        ImVec2 add, remove, lastClip, markers, fade;
        DraggedAsset payload{};
        String error;
        auto frame = [&]
        {
            ImGui::NewFrame();
            if (payload.document)
            {
                CHECK(ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceExtern |
                                                 ImGuiDragDropFlags_SourceNoPreviewTooltip));
                ImGui::SetDragDropPayload(assetPayload, &payload, sizeof(payload));
                ImGui::EndDragDropSource();
            }
            ImGui::SetNextWindowPos({0, 0});
            ImGui::SetNextWindowSize({800, 380});
            CHECK(ImGui::Begin("Timeline", nullptr, ImGuiWindowFlags_MenuBar));
            auto* window = ImGui::GetCurrentWindow();
            const auto& style = ImGui::GetStyle();
            auto advance = [&](const char* label)
            { return ImGui::CalcTextSize(label).x + 2 * style.FramePadding.x + style.ItemSpacing.x; };
            add = {window->DC.MenuBarOffset.x + advance("NLA timeline") + advance("Source clips") + 12,
                   window->MenuBarRect().GetCenter().y};
            remove = {add.x + advance("+ Add Track"), add.y};
            markers = {remove.x + advance("Remove Track"), add.y};
            fade = {markers.x + advance("+ Markers"), add.y};
            view.change = TimelineView::Change::None;
            view.inspect = view.resetClip = false;
            ctx.animation = view;
            CHECK_MSG(timeline.DrawImmediate(tracks, ctx, history, error), "{}", error);
            view = *ctx.animation;
            ImGui::End();
            ImGui::SetNextWindowPos({805, 0});
            ImGui::SetNextWindowSize({385, 650});
            CHECK(ImGui::Begin("Inspector"));
            ctx.animation->change = TimelineView::Change::None;
            CHECK_MSG(timeline.DrawImmediate(properties, ctx, history, error), "{}", error);
            if (ctx.animation->change != TimelineView::Change::None)
                view = *ctx.animation;
            lastClip = GImGui->LastItemData.Rect.GetCenter();
            ImGui::End();
            ImGui::Render();
        };
        auto pointer = [&](float x, float y)
        { io.AddMousePosEvent(canvas.x + x * canvas.scale, canvas.y + y * canvas.scale); };
        auto button = [&](bool down)
        {
            io.AddMouseButtonEvent(0, down);
            frame();
        };
        frame();
        CHECK(canvas.width > 500);
        float x = canvas.width * .6f;
        pointer(x, 48);
        button(true);
        CHECK(view.inspect && view.track == 0 && view.strip == 0 && !view.Apply(scene));
        pointer(x + 40, 48);
        frame();
        CHECK(view.change == TimelineView::Change::Move && view.Apply(scene));
        auto strip = [&]() -> auto& { return scene.tracks[0].strips[0]; };
        CHECK(strip().start > 1 && strip().end > 4 && !history.Modified());
        io.AddKeyEvent(ImGuiKey_Escape, true);
        frame();
        CHECK(view.change == TimelineView::Change::Cancel && !ImGui::GetActiveID());
        SceneData restored;
        CHECK(DecodeDocument(history.Current(), restored));
        scene = std::move(restored);
        io.AddKeyEvent(ImGuiKey_Escape, false);
        button(false);
        CHECK(strip().start == 1 && strip().end == 4 && !history.Modified());

        pointer(x, 48);
        button(true);
        for (float dx : {20.f, 60.f})
        {
            pointer(x + dx, 48);
            frame();
            CHECK(view.Apply(scene) && !history.Modified());
        }
        button(false);
        auto label = view.Apply(scene);
        CHECK(label && !ImGui::GetActiveID() && history.Commit(scene, label, Fields(Section::Tracks)));
        float start = strip().start;
        CHECK(start > 1 && std::abs(strip().end - start - 3) < 1e-5f);
        CHECK(history.Step(false)->label == "Move Timeline Strip");
        CHECK(ApplyPropertyEdit(scene, *history.Step(false), false));
        history.Accept(false);
        CHECK(!history.Modified() && !history.Step(false) && strip().start == 1 && strip().end == 4);
        CHECK(ApplyPropertyEdit(scene, *history.Step(true), true));
        history.Accept(true);
        CHECK(strip().start == start);
        auto path = Format("moved-{}.fndoc", SDL_GetTicksNS());
        String diagnostic;
        CHECK_MSG(SaveDocumentFile(path.c_str(), history.Current(), diagnostic), "{}", diagnostic);
        SceneData reopened;
        CHECK_MSG(LoadDocumentFile(path.c_str(), reopened, diagnostic), "{}", diagnostic);
        CHECK(fs::remove(path.c_str()));
        CHECK(reopened.tracks[0].strips[0].start == start && reopened.tracks[0].strips[0].end == strip().end);
        CHECK(reopened.tracks[0].strips[0].documentID == strip().documentID);
        CHECK(timeline.EvaluateTimeline(scene, start + 1.25f, -1, error));
        CHECK(timeline.EvaluateTimeline(reopened, start + 1.25f, -1, error));
        Compare(scene, reopened);
        auto cooked = Format("moved-{}.fscn", SDL_GetTicksNS());
        CHECK_MSG(CookDesktopScene(cooked.c_str(), history.Current(), diagnostic), "{}", diagnostic);
        SceneData runtime;
        CHECK_MSG(LoadCookedScene(cooked.c_str(), runtime, diagnostic), "{}", diagnostic);
        CHECK(fs::remove(cooked.c_str()));
        CHECK(timeline.EvaluateTimeline(runtime, start + 1.25f, -1, error));
        Compare(scene, runtime);
        history.MarkSaved();
        pointer(12, 48);
        button(true);
        CHECK(view.change == TimelineView::Change::Mute && view.mute);
        button(false);
        view.solo = true;
        view.time = 2;
        ctx.transport = TimelineTransport{2, 4, 2, true};
        pointer(x, 12);
        button(true);
        CHECK(!ctx.transport->playing && ctx.transport->time > 2 && ctx.transport->time < 4);
        pointer(canvas.width + 40, 12);
        button(false);
        CHECK(ctx.transport->time == 4);
        pointer(24, 80);
        button(true);
        CHECK(view.inspect && view.resetClip && view.clip == 1);
        button(false);
        ctx.readOnly = view.live = view.paused = true;
        ctx.transport.reset();
        view.time = 1.5f;
        frame();
        view.solo = false;
        pointer(12, 48);
        button(true);
        CHECK(!view.Apply(scene));
        button(false);
        pointer(x, 48);
        button(true);
        CHECK(view.inspect);
        pointer(x + 40, 48);
        frame();
        CHECK(!view.Apply(scene));
        button(false);
        CHECK(!view.Apply(scene) && !history.Modified());

        scene.clips[0].targetRoot = scene.nodes[0].documentID;
        scene.clips[0].assetID = "model";
        scene.clips[0].part = "take";
        scene.clips[0].end = 3.5f;
        // Check the mount boundary independently of the UI's disabled buttons.
        auto test = Format("timeline-panel-{}.lua", SDL_GetTicksNS());
        std::ofstream(test.c_str()) << R"(
            require("foundation.timeline").register(function() end)
            local old, retained
            require("foundation.editor.ui").panel("probe", "Probe", function(ctx, ui)
                local a = ctx.animation
                local s = a:snapshot()
                local strip = s.tracks[1].strips[1]
                assert(s.clips[1].target and s.clips[1].asset == "model" and s.clips[1].part == "take")
                assert(strip.outside_source)
                local channels = a:channels(s.clips[1], 2, 1, 3, 4)
                assert(#channels == 1 and channels[1].path == "Rotation")
                assert(#channels[1].times == 1 and channels[1].times[1] == 4)
                if not old then
                    old, retained = a, strip
                    assert(not pcall(function() a:edit(strip, "rate", 2) end))
                    return
                end
                assert(not pcall(function() old:snapshot() end))
                assert(not pcall(function() a:edit(retained, "rate", 2) end))
                assert(not pcall(function() a:edit(strip, "rate", 0/0) end))
                a:edit(strip, "influence", 0.75)
                if s.filter == "fail" then error("discard preview") end
            end, {mount = "timeline"})
            require("foundation.editor.ui").panel("props", "Properties", function() end, {mount = "animation_properties"})
        )";
        ScriptHost probe;
        CHECK_MSG(probe.Load(PackageID::Timeline, test.c_str(), error), "{}", error);
        CHECK(fs::remove(test.c_str()));
        auto invoke = [&]
        {
            ImGui::NewFrame();
            ImGui::Begin("Probe");
            bool ok = probe.Find(PackageID::Timeline)->DrawImmediate(0, ctx, history, error);
            ImGui::End();
            ImGui::Render();
            return ok;
        };
        CHECK_MSG(invoke(), "{}", error);
        ++ctx.generation;
        ctx.readOnly = false;
        ctx.animation = TimelineView{.filter = "fail"};
        CHECK(!invoke() && error.find("discard preview") != error.npos);
        CHECK(!ctx.animation->Apply(scene) && strip().influence == .5f);
        ctx.animation = TimelineView{};
        CHECK_MSG(invoke(), "{}", error);
        CHECK(ctx.animation->Apply(scene) && strip().influence == .75f && !history.Modified());

        // Exercise the bundled controls, including the first track in an empty document.
        scene = {};
        history.Reset(scene);
        ++ctx.generation;
        view = {};
        frame();
        auto click = [&](ImVec2 point)
        {
            io.AddMousePosEvent(point.x, point.y);
            button(true);
            button(false);
        };
        auto restore = [&](const DocumentImage& image)
        {
            SceneData decoded;
            CHECK(DecodeDocument(image, decoded));
            scene = std::move(decoded);
        };
        auto commit = [&](TimelineView::Change expected)
        {
            CHECK(view.change == expected && view.Structural());
            auto label = view.Apply(scene);
            CHECK(label && history.Commit(scene, label, Fields(Section::Tracks)));
            frame();
        };
        click(add);
        commit(TimelineView::Change::AddTrack);
        CHECK(scene.tracks.size() == 1 && scene.tracks[0].name == "Track 1" && scene.tracks[0].documentID);
        CHECK(view.track == 0 && view.strip == -1);
        click(remove);
        commit(TimelineView::Change::RemoveTrack);
        CHECK(scene.tracks.empty() && view.track == -1);

        scene = Fixture();
        scene.tracks.clear();
        history.Reset(scene);
        ++ctx.generation;
        view = {};
        frame();
        click(add);
        commit(TimelineView::Change::AddTrack);
        auto firstID = scene.tracks[0].documentID;
        click(add);
        commit(TimelineView::Change::AddTrack);
        CHECK(scene.tracks.size() == 2 && scene.tracks[1].name == "Track 2" && view.track == 1);
        pointer(60, 80);
        button(true);
        button(false);
        CHECK(view.track == 0 && view.strip == -1);
        view.time = .25f;
        click(lastClip);
        commit(TimelineView::Change::AddStrip);
        CHECK(view.track == 0 && view.strip == 0 && strip().clip == 1);
        CHECK(strip().start == .25f && strip().end == 1.25f && strip().clipStart == 1 && strip().clipEnd == 2);
        auto stripID = strip().documentID;
        auto editedPath = Format("tracks-{}.fndoc", SDL_GetTicksNS());
        CHECK_MSG(SaveDocumentFile(editedPath.c_str(), history.Current(), diagnostic), "{}", diagnostic);
        SceneData edited;
        CHECK_MSG(LoadDocumentFile(editedPath.c_str(), edited, diagnostic), "{}", diagnostic);
        CHECK(fs::remove(editedPath.c_str()));
        CHECK(edited.tracks.size() == 2 && edited.tracks[1].strips.empty());
        CHECK(edited.tracks[0].strips[0].documentID == stripID && edited.tracks[0].strips[0].clip == 1);
        auto secondID = scene.tracks[1].documentID;
        CHECK(stripID && secondID && firstID != secondID);
        history.MarkSaved();
        click(remove);
        CHECK(view.change == TimelineView::Change::None && !history.Modified());
        click(remove);
        commit(TimelineView::Change::RemoveTrack);
        CHECK(scene.tracks.size() == 1 && scene.tracks[0].documentID == secondID && view.track == -1);
        restore(history.Destination(false));
        history.Accept(false);
        CHECK(!history.Modified() && scene.tracks.size() == 2 && scene.tracks[0].documentID == firstID);
        CHECK(strip().documentID == stripID && strip().clip == 1);
        restore(history.Destination(true));
        history.Accept(true);
        CHECK(scene.tracks.size() == 1 && scene.tracks[0].documentID == secondID);
        ctx.readOnly = true;
        frame();
        click(add);
        CHECK(!view.Apply(scene));

        // Display order is reversed. Drag the bottom row through a populated row to the top.
        scene = Fixture();
        scene.tracks[0].strips.resize(2);
        scene.tracks[0].strips[1].start = 3.5f;
        scene.tracks.emplace_back().name = "Top";
        history.Reset(scene);
        ++ctx.generation;
        ctx.readOnly = false;
        ctx.transport = TimelineTransport{0, 5, 0, false};
        view = {};
        frame();
        const auto bottom = scene.tracks[0].documentID, middle = scene.tracks[1].documentID;
        const auto original = strip();
        const auto sibling = scene.tracks[0].strips[1].documentID;
        auto preview = [&](float px, float py)
        {
            pointer(px, py);
            frame();
            CHECK(!view.Structural() && !history.Modified());
            auto* label = view.Apply(scene);
            CHECK(label);
            return label;
        };
        pointer(60, 112);
        button(true);
        CHECK(view.track == 0 && view.strip == -1);
        preview(60, 80);
        CHECK(scene.tracks[0].documentID == middle && view.track == 1);
        auto* reorder = preview(60, 48);
        button(false);
        CHECK(scene.tracks[2].documentID == bottom && scene.tracks[2].strips[0].documentID == original.documentID);
        CHECK(view.track == 2 && history.Commit(scene, reorder, Fields(Section::Tracks)));
        CHECK(history.Step(false)->label == "Reorder Timeline Track");
        restore(history.Destination(false));
        history.Accept(false);
        CHECK(scene.tracks[0].documentID == bottom && !history.Modified() && !history.Step(false));
        restore(history.Destination(true));
        history.Accept(true);
        CHECK(scene.tracks[2].documentID == bottom);
        restore(history.Destination(false));
        history.Accept(false);

        // Returning to the original slot must preserve priority and the redo stack.
        pointer(x, 112);
        button(true);
        CHECK(view.strip == 0);
        preview(x, 80);
        CHECK(view.track == 1 && view.strip == 1 && scene.tracks[1].strips[1].start == original.start);
        CHECK(scene.tracks[0].strips[0].documentID == sibling);
        preview(x, 48);
        CHECK(scene.tracks[1].strips.size() == 1 && view.track == 2 && view.strip == 0);
        preview(x, 112);
        button(false);
        CHECK(view.Apply(scene) && strip().documentID == original.documentID);
        CHECK(!history.Commit(scene, "Round trip", Fields(Section::Tracks)) && history.Step(true));

        pointer(x, 112);
        button(true);
        preview(x + 40, 80);
        io.AddKeyEvent(ImGuiKey_Escape, true);
        frame();
        CHECK(view.change == TimelineView::Change::Cancel);
        restore(history.Current());
        io.AddKeyEvent(ImGuiKey_Escape, false);
        button(false);
        CHECK(strip().documentID == original.documentID && strip().start == original.start && !history.Modified());

        pointer(x, 112);
        button(true);
        io.AddKeyEvent(ImGuiMod_Shift, true);
        preview(x + 40, 80);
        button(false);
        auto* moveLabel = view.Apply(scene);
        io.AddKeyEvent(ImGuiMod_Shift, false);
        CHECK(moveLabel && history.Commit(scene, moveLabel, Fields(Section::Tracks)));
        auto moved = scene.tracks[1].strips.back();
        CHECK(moved.documentID == original.documentID && moved.clip == original.clip && moved.start > original.start);
        CHECK(moved.rate == original.rate && moved.influence == original.influence && moved.cyclic == original.cyclic);
        CHECK(std::abs(moved.start * 24 - std::round(moved.start * 24)) < .0001f);
        CHECK(std::abs((moved.end - moved.start) - (original.end - original.start)) < .0001f);
        CHECK(ApplyPropertyEdit(scene, *history.Step(false), false));
        history.Accept(false);
        CHECK(!history.Modified() && !history.Step(false) && strip().documentID == original.documentID);
        CHECK(ApplyPropertyEdit(scene, *history.Step(true), true));
        history.Accept(true);
        CHECK(scene.tracks[1].strips.back().documentID == original.documentID);

        ctx.readOnly = view.live = true;
        ctx.transport.reset();
        frame();
        for (float px : {60.f, x})
        {
            pointer(px, 80);
            button(true);
            pointer(px, 48);
            frame();
            CHECK(!view.Apply(scene));
            button(false);
            CHECK(!view.Apply(scene) && scene.tracks[1].strips.back().documentID == original.documentID);
        }

        // Hold a track at the lower edge to reach lanes beyond the first screen, then cancel.
        ctx.readOnly = false;
        view = {};
        scene.tracks.resize(25);
        history.Reset(scene);
        ++ctx.generation;
        frame();
        auto topID = scene.tracks.back().documentID;
        pointer(32, 48);
        button(true);
        pointer(32, canvas.height + 8);
        for (int i = 0; i < 20; ++i)
        {
            frame();
            view.Apply(scene);
        }
        CHECK(view.track >= 0 && view.track < 25 - int(std::ceil(canvas.height / 32)) &&
              scene.tracks[view.track].documentID == topID);
        io.AddKeyEvent(ImGuiKey_Escape, true);
        frame();
        CHECK(view.change == TimelineView::Change::Cancel);
        restore(history.Current());
        io.AddKeyEvent(ImGuiKey_Escape, false);
        button(false);
        CHECK(scene.tracks.back().documentID == topID && !history.Modified());
        scene = SharedSequence();
        history.Reset(scene);
        ++ctx.generation;
        view = TimelineView{.player = 6};
        ctx.transport = TimelineTransport{0, 2, 0, false};
        frame();
        // The inspected player resolves the shared strip onto B even though A owns its original slot.
        auto folder = fs::current_path() / Format("timeline-drop-{}", SDL_GetTicksNS()).c_str();
        CHECK(fs::create_directory(folder));
        diagnostic.clear();
        auto doc = ProjectLibrary::Text(folder / "Test.fndoc");
        auto library = ProjectLibrary::Open(doc.c_str(), "Assets", true, diagnostic);
        CHECK_MSG(library, "{}", diagnostic);
        auto source = folder / "Assets" / "Move.gltf";
        std::ofstream(source) << R"({
            "asset":{"version":"2.0"},
            "buffers":[{"byteLength":36,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAA"}],
            "bufferViews":[{"buffer":0,"byteLength":36}],
            "accessors":[{"bufferView":0,"byteOffset":8,"componentType":5126,"count":2,"type":"SCALAR","min":[0],"max":[1]},
                         {"bufferView":0,"componentType":5126,"count":2,"type":"VEC3"}],
            "animations":[{"name":"Move","samplers":[{"input":0,"output":1}],
                           "channels":[{"sampler":0,"target":{"node":0,"path":"translation"}}]}],
            "nodes":[{"name":"A"}],"scenes":[{"nodes":[0]}],"scene":0})";
        CHECK_MSG(library->Scan(diagnostic), "{}", diagnostic);
        auto model = library->At(source);
        CHECK(model && model->catalog);
        auto* clip = model->catalog->At(PartType::Clip, 0);
        CHECK(clip);
        SDL_strlcpy(payload.source, model->id.c_str(), sizeof(payload.source));
        SDL_strlcpy(payload.part, clip->id.c_str(), sizeof(payload.part));
        ctx.library = library.get();
        pointer(canvas.width * .62f, 48);
        payload.document = ctx.generation;
        frame();
        CHECK(view.change == TimelineView::Change::None);
        payload.document = 0;
        frame();
        CHECK(view.change == TimelineView::Change::Drop && view.root == 2 && view.part == clip->id &&
              view.asset == model->id && std::abs(view.value.start - 1.f) < .02f);
        scene.tracks.front().strips.clear();
        ++ctx.generation;
        frame();
        float beforePrompt = canvas.y;
        pointer(canvas.width * .62f, 48);
        payload.document = ctx.generation;
        frame();
        payload.document = 0;
        frame();
        CHECK(view.change == TimelineView::Change::None);
        frame();
        CHECK(canvas.y > beforePrompt);
        ++ctx.generation;
        frame();
        CHECK(canvas.y == beforePrompt);
        ctx.library = nullptr;
        library.reset();
        fs::remove_all(folder);
        click(markers);
        commit(TimelineView::Change::AddTrack);
        CHECK(scene.tracks.back().data.type == "markers");
        click(lastClip);
        commit(TimelineView::Change::AddMarker);
        CHECK(scene.tracks.back().data.markers.size() == 1);
        click(fade);
        commit(TimelineView::Change::AddTrack);
        CHECK(scene.tracks.back().data.type == "foundation.light_fade" &&
              scene.tracks.back().data.parameters.size() == 2);
        view.live = true;
        ctx.readOnly = true;
        ctx.transport.reset();
        frame();
        CheckMixer(mixer);
        CheckIK(mixer);
        ImGui::DestroyContext();
    }

    void CheckPlayback(ScriptPackage& timeline, const fs::path& packages)
    {
        auto scene = Fixture();
        auto reference = Fixture();
        DocumentHistory history;
        history.Reset(scene);
        String error;
        auto sample = [&](float time, int solo = -1)
        {
            reference.Evaluate(time, solo);
            CHECK_MSG(timeline.EvaluateTimeline(scene, time, solo, error), "{}", error);
            Compare(reference, scene);
        };
        for (float boundary : {0.f, 1.f, 1.5f, 2.f, 2.5f, 3.f, 3.5f, 4.f, 5.f})
        {
            sample(std::nextafter(boundary, -INFINITY));
            sample(boundary);
            sample(std::nextafter(boundary, INFINITY));
        }
        // Explicit pose expectations also guard changes shared by both schedulers.
        sample(1.5f);
        CHECK(scene.nodes[0].pose.position.x == 6.625f);
        CHECK(scene.nodes[1].pose.scale.x == 2.75f);
        CHECK(scene.nodes[1].world[3] == float4(6.625f, 1, 0, 1));
        sample(2.5f);
        CHECK(scene.nodes[0].pose.position.x == 8.125f);
        sample(3, 0);
        CHECK(scene.nodes[0].pose.position.x == 9 && scene.nodes[1].pose.scale.x == 4.5f);
        sample(0);
        CHECK(scene.nodes[0].pose.position.x == 2 && scene.nodes[1].pose.scale == float3(1));
        CHECK(!history.Commit(scene, "Preview", allFields) && !history.Modified());

        SceneData missing;
        PlaySession withoutPackage(missing);
        CHECK(!withoutPackage.Start(history.Current(), {}, error) && error.find("Timeline") != error.npos);
        SceneData world;
        PlaySession play(world);
        CHECK_MSG(play.Start(history.Current(), {}, error, packages), "{}", error);
        play.paused = true;
        for (int i = 0; i <= 301; ++i)
        {
            CHECK(play.ticks == i);
            reference.Evaluate(std::min(float(i * PlaySession::tickSeconds), 5.f));
            Compare(reference, world);
            CHECK_MSG(play.Advance(.1, false, error) && play.ticks == i, "{}", error);
            CHECK_MSG(play.Advance(0, true, error), "{}", error);
        }
        // A track-free import starts on its first source key, including in Play.
        scene.tracks.clear();
        history.Reset(scene);
        SceneData soloWorld;
        PlaySession solo(soloWorld);
        CHECK_MSG(solo.Start(history.Current(), {}, error, packages), "{}", error);
        CHECK(solo.SampledClip() == 0 && solo.SampleTime() == 2 && soloWorld.nodes[0].pose.position.x == 5);
    }

    void CheckSkin(ScriptPackage& timeline, const char* model)
    {
        Asset::FImportedScene imported;
        String diagnostic;
        CHECK_MSG(Asset::ImportGltf(model, imported, diagnostic), "{}", diagnostic);
        SceneData scene;
        scene.Adopt(std::move(imported));
        CHECK(!scene.clips.empty() && !scene.skins.empty());
        // Keep the original authored sequence for the import check, including camera-only takes.
        DocumentHistory history;
        auto importedScene = scene;
        history.Reset(importedScene);
        importedScene.MigrateTimeline();
        importedScene.MigrateArmatures(true);
        String error;
        for (auto& c : importedScene.components)
        {
            if (c.type == "Animator")
            {
                CHECK(!c.fields[0].target);
                auto owner = std::ranges::find(importedScene.nodes, c.owner, &Node::documentID);
                auto count = std::ranges::count_if(importedScene.components,
                                                   [&](auto& mesh)
                                                   {
                                                       return mesh.type == "Armature" &&
                                                           mesh.armatureAnimator == owner - importedScene.nodes.begin();
                                                   });
                LOG(Editor, LogInfo, "{} Animator on {} drives {} Armatures", model, owner->name, count);
            }
            if (c.type == "Armature")
                CHECK(c.armatureAnimator >= 0);
        }
        if (!scene.tracks.empty())
        {
            TimelinePlayers players;
            players.Sync(importedScene, true);
            for (int frame = 0; frame <= 24; ++frame)
            {
                float seconds = scene.Duration() * (frame / 24.f);
                for (auto& [id, clock] : players.clocks)
                    clock.Seek(seconds);
                scene.Evaluate(seconds);
                CHECK_MSG(timeline.EvaluateTimeline(importedScene, seconds, -1, error, &players), "{}", error);
                Compare(scene, importedScene);
            }
            LOG(Editor, LogInfo, "{} passed 25 imported Timeline pose comparisons", model);
        }
        // Probe imported hand chains against a moving goal on top of the original NLA pose.
        for (int tip : importedScene.order)
        {
            auto& hand = importedScene.nodes[tip];
            int root = importedScene.AnimatorFor(tip);
            if (root < 0 || !hand.joint || !hand.name.starts_with("hand.") || scene.tracks.empty())
                continue;
            IKConstraint arm;
            if (importedScene.BindIK(importedScene.nodes[root].documentID, {.joint = hand.documentID}, &arm))
                continue;
            auto probe = importedScene;
            auto& k = probe.constraints.emplace_back(std::move(arm));
            k.enabled = k.usePole = true;
            TimelinePlayers players;
            players.Sync(probe, true);
            for (int frame = 0; frame <= 24; ++frame)
            {
                float t = frame / 24.f;
                for (auto& [id, clock] : players.clocks)
                    clock.Seek(t * scene.Duration());
                CHECK_MSG(timeline.EvaluateTimeline(probe, t * scene.Duration(), -1, error, &players), "{}", error);
                auto pos = [&](int i) { return float3(probe.nodes[i].world[3]); };
                float upper = length(pos(k.middle) - pos(k.root)), lower = length(pos(tip) - pos(k.middle));
                k.point = pos(k.root) + normalize(float3(1, t - .5f, .5f)) * std::sqrt(upper * upper + lower * lower);
                k.bend = pos(k.root) + float3(0, -1, 0);
                probe.SolveIK();
                CHECK_MSG(k.sampled && k.reachable && length(pos(tip) - k.point) < .0001f, "{} frame {} error {}",
                          hand.name, frame, length(pos(tip) - k.point));
                CHECK(std::abs(length(pos(k.middle) - pos(k.root)) - upper) < .0001f);
                CHECK(std::abs(length(pos(tip) - pos(k.middle)) - lower) < .0001f);
            }
            LOG(Editor, LogInfo, "{} passed 25 moving IK targets on {}", model, hand.name);
        }
        // Exercise the same rig both in solo mode and under overlapping, looping strips.
        scene.tracks.clear();
        for (int clip = 0; clip < int(scene.clips.size()); ++clip)
        {
            auto& c = scene.clips[clip];
            scene.tracks.emplace_back().strips.push_back({.clip = clip,
                                                          .start = .1f * clip,
                                                          .end = 3,
                                                          .clipStart = c.start,
                                                          .clipEnd = c.end,
                                                          .rate = 1.3f,
                                                          .influence = clip ? .35f : 1.f,
                                                          .cyclic = true});
        }
        auto reference = scene;
        history.Reset(scene);
        scene.MigrateArmatures(true);
        CHECK(std::ranges::any_of(scene.components, [](auto& c) { return c.type == "Armature"; }));
        for (auto& mesh : scene.meshes)
            if (mesh.skin >= 0)
                CHECK(!mesh.detached && scene.skins[mesh.skin].root >= 0);
        size_t comparisons = 0, animatorComparisons = 0;
        for (int clip = -1; clip < int(scene.clips.size()); ++clip)
        {
            float begin = clip < 0 ? 0.f : scene.clips[clip].start;
            float end = clip < 0 ? scene.Duration() : scene.clips[clip].end;
            SceneData world;
            PlaySession play(world);
            auto driver =
                std::ranges::find_if(scene.components, [&](auto& c)
                                     { return c.type == "Animator" && scene.AnimatorClip(c.owner, clip) >= 0; });
            bool animate = driver != scene.components.end();
            if (clip >= 0 && !animate)
                for (auto& ch : scene.clips[clip].channels)
                    CHECK_MSG(!scene.nodes[ch.node].joint, "Unrouted rig take {}", scene.clips[clip].name);
            if (animate)
            {
                auto actor = scene;
                actor.tracks.clear();
                auto root = driver->owner;
                actor.components[driver - scene.components.begin()].fields[0].target = actor.clips[clip].documentID;
                actor.components.push_back(
                    {.owner = root, .type = "LuaBehaviour", .scriptName = "Scrub.lua", .scriptSource = R"(
                        local f = require("foundation")
                        return {
                            start = function(self)
                                self.player = assert(f.animator(self.node))
                                self.frame = 0
                            end,
                            fixed_update = function(self)
                                self.frame = self.frame + 1
                                self.player:phase(self.frame / 24)
                            end
                        }
                    )"});
                DocumentHistory source;
                source.Reset(actor);
                CHECK_MSG(play.Start(source.Current(), {}, error), "{}", error);
                play.paused = true;
            }
            for (int frame = 0; frame <= 24; ++frame)
            {
                float time = std::lerp(begin, end, frame / 24.f);
                reference.Evaluate(time, clip);
                CHECK_MSG(timeline.EvaluateTimeline(scene, time, clip, error), "{}", error);
                Compare(reference, scene);
                if (animate)
                {
                    if (frame)
                        CHECK_MSG(play.Advance(0, true, error), "{}", error);
                    Compare(reference, world);
                }
                for (size_t i = 0; i < scene.meshes.size(); ++i)
                {
                    auto& a = reference.meshes[i];
                    auto& b = scene.meshes[i];
                    if (a.skin < 0)
                        continue;
                    a.PackSkin(reference.skins[a.skin], reference.nodes);
                    b.PackSkin(scene.skins[b.skin], scene.nodes);
                    CHECK(!a.packed.empty() && a.packed.size() == b.packed.size());
                    CHECK(!std::memcmp(a.packed.data(), b.packed.data(), a.packed.size() * sizeof(FDynamicVertex)));
                    ++comparisons;
                    if (animate)
                    {
                        auto& animated = world.meshes[i];
                        animated.PackSkin(world.skins[animated.skin], world.nodes);
                        CHECK(animated.packed.size() == a.packed.size());
                        CHECK(
                            !std::memcmp(a.packed.data(), animated.packed.data(), a.packed.size() * sizeof(FDynamicVertex)));
                        ++animatorComparisons;
                    }
                }
            }
        }
        CHECK(comparisons > 0 && animatorComparisons > 0);
        LOG(Editor, LogInfo, "{} passed {} Animator skin comparisons", model, animatorComparisons);
        LOG(Editor, LogInfo, "{} passed {} skinned mesh comparisons across {} clips", model, comparisons,
            scene.clips.size());
    }
} // namespace

void TestTimeline(const fs::path& packages, const char* model)
{
    ScriptHost host;
    String error;
    auto load = [&](PackageID id, const fs::path& entry)
    {
        auto bytes = entry.u8string();
        return host.Load(id, reinterpret_cast<const char*>(bytes.c_str()), error);
    };
    auto timeline = packages / "Timeline" / "editor.lua";
    auto triLight = packages / "TriLight" / "editor.lua";
    CHECK_MSG(load(PackageID::Timeline, timeline), "{}", error);
    CHECK_MSG(load(PackageID::TriLight, triLight), "{}", error);
    auto* lights = host.Find(PackageID::TriLight);
    lights->Panels()[0].open = true;
    auto project = fs::path(Format("test-package-{}.lua", SDL_GetTicksNS()).c_str());
    std::ofstream(project) << R"(
        local editor = require("foundation.editor")
        editor.command("trilight.create", "Project command", function(ctx)
            ctx.services:find("timeline.transport", 1):seek(3)
        end)
        editor.panel("trilight.panel", "Project panel", function(ctx, ui) ui:command("trilight.create") end)
    )";
    CHECK_MSG(load(PackageID::Project, project), "{}", error);
    CHECK(host.Packages().size() == 3);
    auto* local = host.Find(PackageID::Project);
    CHECK(!local->Panels()[0].open && lights->Panels()[0].open);
    auto scene = Fixture();
    DocumentHistory history;
    history.Reset(scene);
    ScriptContext ctx{scene, 1, 0, TimelineTransport{0, 5, 0, false}};
    CHECK(local->Run(0, ctx, history, error) && ctx.transport->time == 3 && !ctx.transport->playing);
    std::ofstream(project) << "error('broken project reload')";
    CHECK(!load(PackageID::Project, project) && host.Find(PackageID::Project) == local);
    auto* previous = host.Find(PackageID::Timeline);
    std::ofstream(project) << "return {}";
    CHECK(!load(PackageID::Timeline, project) && host.Find(PackageID::Timeline) == previous);
    std::ofstream(project) << "require('foundation.timeline').register(function() end)";
    CHECK(!load(PackageID::Timeline, project) && host.Find(PackageID::Timeline) == previous);
    CHECK(error.find("panels") != error.npos);
    CHECK(previous->EvaluateTimeline(scene, 1.5f, -1, error) && scene.nodes[0].pose.position.x == 6.625f);
    std::ofstream(project) << "require('foundation').component('trilight.rig', {power='number'})";
    CHECK(!load(PackageID::Project, project) && host.Find(PackageID::Project) == local);
    CHECK(error.find("already belongs") != error.npos);
    CHECK_MSG(load(PackageID::Timeline, timeline), "{}", error);
    CHECK(host.Find(PackageID::TriLight) == lights && host.Find(PackageID::Project) == local);
    CHECK_MSG(load(PackageID::Project, triLight), "{}", error);
    lights = host.Find(PackageID::TriLight);
    CHECK(lights->Panels()[0].open && host.Find(PackageID::Project) == local);
    CHECK_MSG(lights->Run(1, ctx, history, error), "{}", error);
    CHECK(ctx.transport->time == 1.5f && ctx.transport->playing && !history.Modified());
    // A failed callback must never apply a partially submitted pose.
    std::ofstream(project) << R"(
        local t = require("foundation.timeline")
        local ui = require("foundation.editor.ui")
        ui.panel("timeline", "Timeline", function() end, {mount = "timeline"})
        ui.panel("props", "Properties", function() end, {mount = "animation_properties"})
        t.register(function() t.sample(1, 4, 1) t.sample(99, 0, 1) end)
    )";
    ScriptHost invalid;
    auto path = project.u8string();
    CHECK(invalid.Load(PackageID::Timeline, reinterpret_cast<const char*>(path.c_str()), error));
    CHECK(!invalid.Find(PackageID::Timeline)->EvaluateTimeline(scene, 0, -1, error));
    CHECK(error.find("invalid clip") != error.npos && scene.nodes[0].pose.position.x == 6.625f);
    // At 1.5 seconds a native scheduler would have animated the root.
    CHECK(!invalid.Evaluate(scene, 1.5f, -1));
    CHECK(scene.nodes[0].pose.position.x == 2);
    CHECK(!invalid.Evaluate(scene, 1.5f, 0));
    CHECK(scene.nodes[0].pose.position.x == 2);
    auto entry = timeline.u8string();
    CHECK(invalid.Load(PackageID::Timeline, reinterpret_cast<const char*>(entry.c_str()), error));
    CHECK(invalid.Evaluate(scene, 1.5f, -1));
    CHECK(scene.nodes[0].pose.position.x == 6.625f);
    CHECK(fs::remove(project));
    auto& evaluator = *host.Find(PackageID::Timeline);
    CheckRigRouting();
    CheckAnimators(packages);
    CheckPlayers(evaluator, packages);
    CheckEventsAndTracks(evaluator, packages);
    CHECK_MSG(load(PackageID::Animator, packages / "Animator" / "editor.lua"), "{}", error);
    CheckPanels(evaluator, *host.Find(PackageID::Animator));
    CheckPlayback(evaluator, packages);
    if (model)
        CheckSkin(evaluator, model);
}
