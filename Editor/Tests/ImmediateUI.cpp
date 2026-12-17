#include <SDL3/SDL.h>
#include <cstdlib>
#include <fstream>
#include <imgui_internal.h>
#include "../AssetDrag.hpp"
#include "../PlaySession.hpp"
#include "../Style.hpp"
#include "../Progress.hpp"
#include <Renderer/Rasterizer/LightmapBake.hpp>
#include <Math/ModelViewProjection.hpp>
#include "../ProjectLibrary.hpp"
#include "../ScriptPackage.hpp"

using namespace Editor;

static void TestTimedProgress()
{
    UI::ProgressTimer timer;
    timer.Start(10);
    timer.Pause(13);
    CHECK(timer.Elapsed(40) == 3);
    timer.Resume(40);
    timer.Resume(41);
    CHECK(timer.Elapsed(42) == 5);
    timer.Start(43);
    CHECK(timer.Elapsed(43) == 0);

    using UI::Progress;
    auto samples = Progress::Measure(5, 16, 64);
    CHECK(samples.Caption() == "Elapsed 00:05    Remain 00:15    25%");
    CHECK(Progress::Measure(5, 16, 64, 10).Remaining() == 5);
    CHECK(Progress::Measure(5, 16, 64, 60).Remaining() == 15);
    CHECK(Progress::Measure(5, 0, 0, 10).Percent() == 50);
    CHECK(Progress::Measure(1, 0, 64).Caption() == "Elapsed 00:01    Remain --:--    0%");
    CHECK(Progress::Measure(3601, 10, 0).Caption() == "Elapsed 1:00:01");
    CHECK(Progress::Measure(10, 100, 100).Percent() == 99);
    auto cache = samples;
    cache.cacheRSE = .125f;
    CHECK(cache.Caption() == "Elapsed 00:05    Remain 00:15    25%    Cache RSE 12.5%");
    cache.fraction = -1;
    cache.stage = "Refining cache";
    cache.targetCacheRSE = .1f;
    CHECK(cache.Caption() == "Elapsed 00:05    Cache RSE 12.5%    Target 10.0%");
    cache.percentile = 99;
    cache.converged = 28412;
    cache.probeCount = 32734;
    cache.paths = 5000000001ull;
    CHECK(cache.Caption() == "Elapsed 00:05    28412/32734 converged    P99 RSE 12.5%    Target 10.0%    5000000001 paths");
    Progress done{.elapsed = 1.25, .fraction = 1, .finished = true};
    CHECK(done.Percent() == 100 && done.Caption() == "Time: 1.25 s");
    done.paths = 5921920;
    CHECK(done.Caption() == "Time: 1.25 s    5921920 paths");

    ImGui::NewFrame();
    ImGui::SetNextWindowSize({600, 220});
    ImGui::Begin("Progress test");
    for (float width : {450.f, 170.f, 90.f})
    {
        UI::TimedProgressBar({.elapsed = 5, .fraction = .25, .stage = "Training", .cacheRSE = .125f}, width, ImGui::GetFrameHeight());
        CHECK(ImGui::GetItemRectSize().x == width);
    }
    for (auto p : {samples, cache, Progress{5, -1, false, true}, done})
    {
        UI::TimedProgressBar(p, 450, ImGui::GetFrameHeight(), "16 / 64 spp");
        CHECK(ImGui::GetItemRectSize().x == 450);
        UI::TimedProgressBar(p, 48, ImGui::GetTextLineHeight());
        CHECK(ImGui::GetItemRectSize().x == 48);
    }
    ImGui::End();
    ImGui::Render();

    // Hover a bar long enough for ImGui's normal tooltip delay. A mixed tile
    // and a short final tile exercise all three states in the same grid.
    const uint32_t tiles[]{0, 2, 1, 1};
    cache.convergedPerTile = tiles;
    cache.probesPerTile = 2;
    cache.probeCount = 7;
    cache.converged = 4;
    auto tooltipHeight = [&](const Progress& progress, bool hovered)
    {
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(hovered ? 100.f : 590.f, 30.f);
        for (int frame = 0; frame < 40; ++frame)
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos({10, 10});
            ImGui::SetNextWindowSize({550, 100});
            ImGui::Begin("Bake hover test", nullptr, ImGuiWindowFlags_NoDecoration);
            UI::TimedProgressBar(progress, 460, 32);
            ImGui::End();
            ImGui::Render();
        }
        for (auto* window : GImGui->Windows)
            if (window->Active && !window->Hidden && (window->Flags & ImGuiWindowFlags_Tooltip))
                return window->Size.y;
        return 0.f;
    };
    CHECK(tooltipHeight(cache, false) == 0);
    const float plain = tooltipHeight(samples, true);
    CHECK(plain > 0 && tooltipHeight(cache, true) > plain + 3 * ImGui::GetFontSize());
    cache.finished = true;
    CHECK(tooltipHeight(cache, true) > plain + 3 * ImGui::GetFontSize());

    LightmapBakeDebug lm{};
    lm.size = 1024;
    lm.coverage = lm.total = 3;
    lm.At(0).covered = 2;
    lm.At(0).trained = lm.At(0).gathered = lm.At(0).converged = 1;
    lm.At(lm.size * lm.size - 1).covered = 1;
    CHECK(lm.tiles.front().covered == 2 && lm.tiles.back().covered == 1);
    lm.stats.adaptive = true;
    lm.cacheTarget = .05f;
    lm.gatherTarget = .01f;
    samples.lightmap = &lm;
    for (auto phase : {lm.Train, lm.Refine, lm.Gather, lm.Finished})
    {
        lm.phase = phase;
        if (phase == lm.Gather)
        {
            lm.stats.occupiedCells = 3;
            lm.stats.blackCells = lm.stats.cacheConverged = 1;
            lm.extraBlocks.front() = 2;
            lm.extraBlocks.back() = 1;
            CHECK(lm.stats.CacheLimited() == 1);
        }
        CHECK(tooltipHeight(samples, true) > plain + 3 * ImGui::GetFontSize());
    }
}

static void TestGameGizmos()
{
    SceneData source, world;
    source.nodes.emplace_back().documentID = 1;
    source.order.push_back(0);
    source.components.push_back({.owner = 1, .type = "LuaBehaviour", .scriptName = "HUD.lua",
                                 .scriptSource = R"(
        local game = require("foundation")
        local saved
        return {
            fixed_update = function(self)
                assert(not pcall(function() saved:size() end))
                self.fail = true
            end,
            on_draw_gizmos = function(self, g)
                assert(not g.pointer and not g.hit_test)
                if saved then assert(not pcall(function() saved:size() end)) end
                saved = g
                local w, h = g:size()
                assert(math.abs(w-320)<.01 and math.abs(h-180)<.01)
                local x,y = g:world_to_screen(0,0,-3)
                assert(math.abs(x-w/2)<.01 and math.abs(y-h/2)<.01)
                assert(g:world_to_screen(0,0,3)==nil and g:world_to_screen(30,0,-1)==nil)
                assert(not pcall(game.set_status, "mutated"))
                assert(not pcall(game.set_local_pose,self.node,0,0,1))
                assert(not pcall(function() g:circle(0,0,-1) end))
                local ink = {1, .5, 0, 1}
                g:line(x-3,y,x+3,y,ink)
                g:circle(x,y,6,ink)
                g:circle_filled(x,y,2,ink)
                g:rect(1,2,3,4,ink)
                g:rect_filled(1,2,3,4,ink)
                assert(g:measure("test")>0)
                g:text(10,10,"test",ink)
                g:text_centered(x,y,"center",ink)
                g:line3d(0,0,-1,1,1,-1,ink,false)
                g:polyline3d({{1,0,0},{0,1,0},{0,0,1}},ink)
                g:box3d(0,0,-1,2,2,2,ink)
                g:sphere3d(0,0,-2,1,ink)
                if self.fail then error("bad overlay") end
            end
        }
    )"});
    DocumentHistory history;
    history.Reset(source);
    PlaySession session(world);
    std::string error;
    CHECK_MSG(session.Start(history.Current(), {}, error), "{}", error);
    GameGizmoFrame frame;
    frame.projection = infinitePerspectiveRHReverseZ(1.f, 16.f / 9, .1f);
    session.paused = true;
    for (int i = 0; i < 3; ++i)
    {
        ImGui::NewFrame();
        ImGui::Begin("HUD");
        auto* list = ImGui::GetWindowDrawList();
        int before = list->VtxBuffer.Size;
        bool ok = session.DrawGizmos(frame, 5, 10, UI::Pixels(320), UI::Pixels(180), error);
        CHECK_MSG(ok == (i < 2), "{}", error);
        CHECK(list->VtxBuffer.Size > before && session.status.empty());
        if (ok)
        {
            CHECK(session.ticks == 0 && frame.lines.size() == 111);
            CHECK(!frame.lines[0].depthTest && frame.lines[1].depthTest);
            CHECK(frame.lines[1].a == float3(1, 0, 0) && frame.lines[1].b == float3(0, 1, 0));
        }
        else
            CHECK(frame.lines.empty() && error.find("on_draw_gizmos") != error.npos &&
                  error.find("bad overlay") != error.npos);
        ImGui::End();
        ImGui::Render();
        if (i == 1)
            CHECK_MSG(session.Advance(0, true, error), "{}", error);
    }
}

void TestImmediateUI(const char* test, const char* example)
{
    ImGui::SetAllocatorFunctions([](size_t size, void*) { return std::malloc(size); },
                                 [](void* p, void*) { std::free(p); });
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {900, 600};
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.ConfigInputTrickleEventQueue = false;
    SceneData scene;
    scene.nodes.emplace_back();
    scene.order.push_back(0);
    scene.lights.push_back({0, {.flags = kGSLightTypePoint, .power = 4}});
    DocumentHistory history;
    history.Reset(scene);
    ScriptContext ctx{scene, 1, 0, TimelineTransport{0, 4, 0, false}};
    ctx.iconAtlas = 42;
    std::string error;
    std::unique_ptr<ScriptPackage> scripts;
    auto load = [&](const char* path)
    {
        CHECK_MSG(ScriptPackage::Load(scripts, path, error), "{}", error);
        CHECK(scripts->Panels().size() == 1 && scripts->Panels()[0].open && scripts->Panels()[0].immediate);
    };
    DraggedAsset payload{};
    auto frame = [&](const char* phase, bool success = true)
    {
        CHECK_MSG(scripts->Evaluate(std::string("phase = '") + phase + "'", ctx, history, error), "{}", error);
        ImGui::NewFrame();
        if (payload.document)
        {
            CHECK(ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceExtern |
                                             ImGuiDragDropFlags_SourceNoPreviewTooltip));
            ImGui::SetDragDropPayload(assetPayload, &payload, sizeof(payload));
            ImGui::EndDragDropSource();
        }
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize({640, 400});
        CHECK(ImGui::Begin("Test", nullptr, ImGuiWindowFlags_NoDecoration));
        auto* window = ImGui::GetCurrentWindow();
        const int clipDepth = window->DrawList->_ClipRectStack.Size;
        const int idDepth = window->IDStack.Size;
        const int groupDepth = GImGui->GroupStack.Size;
        const int vertices = window->DrawList->VtxBuffer.Size;
        bool ok = scripts->DrawImmediate(0, ctx, history, error);
        CHECK_MSG(ok == success, "phase {}: {}", phase, error);
        CHECK(window->DrawList->_ClipRectStack.Size == clipDepth && window->IDStack.Size == idDepth);
        CHECK(GImGui->GroupStack.Size == groupDepth && !GImGui->DisabledStackSize);
        CHECK(window->DrawList->VtxBuffer.Size > vertices);
        ImGui::End();
        ImGui::Render();
    };

    load(test);
    io.AddMousePosEvent(60, 55);
    frame("warmup");
    io.AddMouseWheelEvent(0, 1);
    frame("wheel");
    io.AddMouseButtonEvent(0, true);
    frame("press");
    CHECK(ctx.transport->time == 1 && ImGui::GetActiveID() && scripts->Panels()[0].ui.HasKeyboardFocus());
    io.AddKeyEvent(ImGuiMod_Shift, true);
    io.AddMousePosEvent(760, 440);
    frame("drag");
    CHECK(ctx.transport->time == 3);
    io.AddMouseButtonEvent(0, false);
    io.AddKeyEvent(ImGuiMod_Shift, false);
    frame("release");
    CHECK(ctx.transport->time == 4 && !ImGui::GetActiveID());
    io.AddMousePosEvent(60, 55);
    io.AddMouseButtonEvent(0, true);
    frame("press");
    io.AddKeyEvent(ImGuiKey_RightArrow, true);
    frame("key");
    io.AddKeyEvent(ImGuiKey_RightArrow, false);
    io.AddKeyEvent(ImGuiKey_Escape, true);
    frame("cancel");
    CHECK(!ImGui::GetActiveID());
    io.AddKeyEvent(ImGuiKey_Escape, false);
    io.AddMouseButtonEvent(0, false);
    frame("fail", false);
    CHECK(error.find("nested draw failure") != error.npos && !history.Modified());
    CHECK(scene.lights[0].light.power == 4 && ctx.transport->time == 1 && !ctx.transport->looping);
    frame("edit");
    CHECK(history.Step(false) && history.Step(false)->label == "Panel power");
    CHECK(scene.lights[0].light.power == 10 && ctx.transport->time == 2 && ctx.transport->playing &&
          ctx.transport->looping);
    CHECK(ApplyPropertyEdit(scene, *history.Step(false), false));
    history.Accept(false);
    CHECK(scene.lights[0].light.power == 4 && !history.Modified());

    // Exercise preview, stale document rejection and delivery through ImGui's payload protocol.
    namespace fs = std::filesystem;
    auto folder = fs::current_path() / Format("ui-drop-{}", SDL_GetTicksNS()).c_str();
    CHECK(fs::create_directory(folder));
    String diagnostic;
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
    payload.document = ctx.generation + 1;
    frame("stale");
    payload.document = ctx.generation;
    frame("preview");
    payload.document = 0;
    frame("drop");
    ctx.library = nullptr;
    library.reset();
    fs::remove_all(folder);

    // Exercise the actual Lua field, including name filtering and deferred viewport delivery.
    scene.nodes.push_back({.name = "Foot", .documentID = 101});
    scene.nodes.push_back({.name = "LeftHand", .documentID = 103});
    scene.nodes.push_back({.name = "RightHand", .documentID = 102});
    scene.order.insert(scene.order.end(), {1, 2, 3});
    ObjectPicker picker;
    ctx.objectPicker = &picker;
    auto click = [&](float x, const char* phase = "pick")
    {
        io.AddMousePosEvent(x, 17);
        frame(phase);
        io.AddMouseButtonEvent(0, true);
        frame(phase);
        io.AddMouseButtonEvent(0, false);
        frame(phase);
    };
    click(198);
    CHECK(picker.Active() && picker.Allows(101) && picker.Allows(102) && !picker.Allows(103));
    auto first = picker.ticket;
    picker.Submit(first, ctx.generation, 103);
    CHECK(picker.Active() && picker.rejected);
    picker.Submit(first, ctx.generation, 101);
    frame("pick_result");
    CHECK(!picker.ticket && ctx.selected == 0 && !history.Modified());
    click(198, "pick_all");
    CHECK(picker.Active() && picker.Allows(103));
    picker.Submit(first, ctx.generation, 101);
    picker.Submit(picker.ticket, ctx.generation + 1, 101);
    CHECK(picker.Active() && !picker.rejected);
    picker.Submit(picker.ticket, ctx.generation, 101);
    frame("pick_removed");
    CHECK(!picker.ticket);
    click(198);
    CHECK(picker.Active());
    click(198);
    CHECK(!picker.ticket);
    click(40);
    frame("pick");
    io.AddInputCharactersUTF8("hAnD");
    frame("pick");
    io.AddKeyEvent(ImGuiKey_Enter, true);
    frame("pick_search");
    io.AddKeyEvent(ImGuiKey_Enter, false);
    frame("pick");
    // The first mouse row resolves an ID independently of keyboard activation.
    click(40);
    frame("pick");
    auto& popups = GImGui->OpenPopupStack;
    CHECK(popups.Size == 1 && popups[0].Window && popups[0].Window->DC.ChildWindows.Size == 1);
    auto* rows = popups[0].Window->DC.ChildWindows[0];
    io.AddMousePosEvent(rows->Pos.x + 15, rows->Pos.y + 6);
    io.AddMouseButtonEvent(0, true);
    frame("pick");
    io.AddMouseButtonEvent(0, false);
    frame("pick_result");
    CHECK(popups.empty());
    click(198);
    CHECK(picker.Active());
    picker.Submit(picker.ticket, ctx.generation, 101);
    ctx.selected = 2;
    frame("pick");
    CHECK(!picker.ticket);
    ctx.selected = 0;
    ctx.objectPicker = nullptr;

    load(example);
    frame("example");
    io.AddMousePosEvent(320, 150);
    io.AddMouseButtonEvent(0, true);
    frame("scrub");
    CHECK(!ctx.transport->playing && ctx.transport->time > 1 && ctx.transport->time < 3);
    io.AddMousePosEvent(800, 500);
    frame("outside");
    CHECK(ctx.transport->time == 4);
    io.AddKeyEvent(ImGuiKey_Escape, true);
    frame("restore");
    CHECK(ctx.transport->time == 2 && ctx.transport->playing && !history.Modified() && history.Step(true));
    io.AddMouseButtonEvent(0, false);
    io.AddKeyEvent(ImGuiKey_Escape, false);
    ctx.transport.reset();
    frame("unavailable");
    scripts.reset();
    TestTimedProgress();
    TestGameGizmos();
    ImGui::DestroyContext();
}
