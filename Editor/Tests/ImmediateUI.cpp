#include <SDL3/SDL.h>
#include <cstdlib>
#include <fstream>
#include <imgui_internal.h>
#include "../AssetDrag.hpp"
#include "../ProjectLibrary.hpp"
#include "../ScriptPackage.hpp"

using namespace Editor;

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
    ImGui::DestroyContext();
}
