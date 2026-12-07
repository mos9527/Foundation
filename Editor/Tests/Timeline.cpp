#include <Asset/Importer/Gltf.hpp>
#include <SDL3/SDL.h>
#include <fstream>
#include "../PlaySession.hpp"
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
        move.times = {2, 4};
        move.values = {float4(4, 0, 0, 0), float4(12, 0, 0, 0)};
        move.interpolation = Interpolation::Linear;
        auto& rotate = base.channels.emplace_back();
        rotate.node = 1;
        rotate.path = ChannelPath::Rotation;
        rotate.interpolation = Interpolation::Linear;
        rotate.times = {2, 4};
        rotate.values = {float4(0, 0, 0, 1), float4(0, 0, 1, 0)};
        auto& scale = base.channels.emplace_back();
        scale.node = 1;
        scale.path = ChannelPath::Scale;
        scale.interpolation = Interpolation::Cubic;
        scale.times = {2, 4};
        scale.values = {float4(0), float4(1), float4(1), float4(0), float4(3), float4(0)};
        auto& overlay = scene.clips.emplace_back();
        overlay.start = 1;
        overlay.end = 2;
        auto& step = overlay.channels.emplace_back();
        step.times = {1, 1.5f, 2};
        step.values = {float4(9, 0, 0, 0), float4(19, 0, 0, 0), float4(29, 0, 0, 0)};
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

    void CheckPlayback(ScriptPackage& timeline, const fs::path& packages)
    {
        auto scene = Fixture();
        auto reference = Fixture();
        DocumentHistory history;
        history.Reset(scene);
        std::string error;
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
        std::string error;
        size_t comparisons = 0;
        for (int clip = -1; clip < int(scene.clips.size()); ++clip)
        {
            float begin = clip < 0 ? 0.f : scene.clips[clip].start;
            float end = clip < 0 ? scene.Duration() : scene.clips[clip].end;
            for (int frame = 0; frame <= 24; ++frame)
            {
                float time = std::lerp(begin, end, frame / 24.f);
                reference.Evaluate(time, clip);
                CHECK_MSG(timeline.EvaluateTimeline(scene, time, clip, error), "{}", error);
                Compare(reference, scene);
                for (size_t i = 0; i < scene.meshes.size(); ++i)
                {
                    auto& a = reference.meshes[i];
                    auto& b = scene.meshes[i];
                    if (a.skin < 0)
                        continue;
                    a.PackSkin(reference.skins[a.skin], reference.nodes);
                    b.PackSkin(scene.skins[b.skin], scene.nodes);
                    CHECK(!a.packed.empty() && a.packed.size() == b.packed.size());
                    CHECK(!std::memcmp(a.packed.data(), b.packed.data(), a.packed.size() * sizeof(FQVertex)));
                    ++comparisons;
                }
            }
        }
        CHECK(comparisons > 0);
        LOG(Editor, LogInfo, "{} passed {} skinned mesh comparisons across {} clips", model, comparisons,
            scene.clips.size());
    }
} // namespace

void TestTimeline(const fs::path& packages, const char* model)
{
    ScriptHost host;
    std::string error;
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
        t.register(function() t.sample(1, 4, 1) t.sample(99, 0, 1) end)
    )";
    ScriptHost invalid;
    auto path = project.u8string();
    CHECK(invalid.Load(PackageID::Timeline, reinterpret_cast<const char*>(path.c_str()), error));
    CHECK(!invalid.Find(PackageID::Timeline)->EvaluateTimeline(scene, 0, -1, error));
    CHECK(error.find("invalid clip") != error.npos && scene.nodes[0].pose.position.x == 6.625f);
    invalid.Evaluate(scene, 0, -1);
    CHECK(scene.nodes[0].pose.position.x == 2);
    CHECK(fs::remove(project));
    auto& evaluator = *host.Find(PackageID::Timeline);
    CheckPlayback(evaluator, packages);
    if (model)
        CheckSkin(evaluator, model);
}
