#include "../ScriptPackage.hpp"
#include <Core/LogSink.hpp>
#include <SDL3/SDL.h>
#include <fstream>

using namespace Editor;
namespace fs = std::filesystem;

static void TestConsole(std::unique_ptr<ScriptPackage>& scripts, const char* entry)
{
    SceneData scene;
    scene.nodes.emplace_back();
    scene.order.push_back(0);
    scene.lights.push_back({0, {.flags = kGSLightTypePoint, .power = 4}});
    DocumentHistory history;
    history.Reset(scene);
    ScriptContext ctx{scene, 1, 0, TimelineTransport{0, 5, 0, false}};
    std::vector<std::string> output;
    Foundation_SetLogSink([](void* sink, LogLevel, const char*, double, const char* message)
                          { static_cast<std::vector<std::string>*>(sink)->emplace_back(message); }, &output);
    std::string error;
    int root = -1;
    auto eval = [&](std::string_view code)
    {
        output.clear();
        error.clear();
        return scripts->Evaluate(code, ctx, history, error, &root);
    };
    CHECK(eval("6 * 7, nil, true") && output.size() == 1 && output[0].ends_with("42\tnil\ttrue"));
    CHECK(eval("local t = {}; for i=1,256 do t[i]=i end; return table.unpack(t)") && output.size() == 1 &&
          output[0].ends_with("255\t256"));
    CHECK(eval("value = require('settings').offset\nfunction triple(n) return n * 3 end") && output.empty());
    std::unique_ptr<ScriptPackage> scratch;
    CHECK_MSG(ScriptPackage::Load(scratch, nullptr, error), "{}", error);
    auto scratchEval = [&](std::string_view code)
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

static void TestTriLight(const char* entry, const fs::path& folder, std::unique_ptr<ScriptPackage>& scripts)
{
    SceneData scene;
    scene.nodes.push_back({.name = "Subject parent", .rest = {.position = {4, 5, 6}, .scale = {2, 2, 2}}});
    scene.nodes.push_back({.name = "Tri-Light Rig", .parent = 0, .rest = {.position = {0, 3, 1}}, .origin = {1, 0, 0}});
    scene.order = {0, 1};
    scene.Evaluate(0);
    DocumentHistory history;
    history.Reset(scene);
    ScriptContext ctx{scene, 1, 1};
    std::string error;
    CHECK_MSG(ScriptPackage::Load(scripts, entry, error), "{}", error);
    CHECK(scripts->Panels().size() == 1 && !scripts->Panels()[0].open);
    std::vector<PanelItem> items;
    CHECK(scripts->Describe(0, ctx, items, error) && items.size() == 1 && items[0].command == 0);
    int root;
    CHECK_MSG(scripts->Run(0, ctx, history, error, &root), "{}", error);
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
    inspect(root, 3);
    CHECK(items[0].text == "Key power" && items[1].text == "Fill power" && items[2].text == "Rim power");
    for (size_t i = 0; i < 3; ++i)
        CHECK(items[i].power.Resolve(scene, ctx.generation) == &scene.lights[i]);
    ctx.transport = TimelineTransport{0, 3, 0, false};
    inspect(root, 4);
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
    std::vector<GizmoLine> lines;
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
    auto path = (folder / "rig.fndoc").string();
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
    CHECK(scene.nodes[root].documentID == id && scene.lights[0].documentID == lightID);
    ctx.selected = -1;
    int second;
    CHECK_MSG(scripts->Run(0, ctx, history, error, &second), "{}", error);
    scene.Evaluate(0);
    guides(6);
    CHECK(second != root && scene.nodes[second].rest.position == float3(0));
    inspect(root, 3);
    CHECK(items[0].power.id == lightID);
    inspect(second, 3);
    CHECK(items[0].power.id == scene.lights[3].documentID);
    CHECK(lines[0].b == scene.nodes[root].rest.position && lines[1].b == float3(0));
    scene.nodes[root].visible = false;
    guides(3);
    scene.nodes[root].visible = true;
    scene.nodes[scene.lights[1].node].visible = false;
    guides(5);
    CHECK(scene.Reparent(scene.lights[0].node, 1));
    scene.Evaluate(0);
    guides(4);
    inspect(root, 2);
    CHECK(items[0].text == "Fill power");
    Vector<GeometryHandle> geometry(GLOBAL_ALLOC);
    Vector<TextureHandle> textures(GLOBAL_ALLOC);
    scene.DeleteSubtree(second, geometry, textures);
    guides(1);
    CHECK(fs::remove(path));
}

int main(int argc, char** argv)
{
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
    std::unique_ptr<ScriptPackage> scripts;
    std::string error;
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
    std::vector<PanelItem> inspectorItems;
    scene.nodes[0].tag = "test";
    CHECK(!scripts->DescribeInspector(0, ctx, inspectorItems, error) && error.find("from a command") != error.npos);
    CHECK(inspectorItems.empty() && ctx.transport->time == 2 && !ctx.transport->playing);
    CHECK(scripts->DescribeInspector(0, ctx, inspectorItems, error) && inspectorItems.empty());
    scene.nodes[0].tag.clear();
    std::vector<GizmoLine> lines;
    CHECK(!scripts->BuildGizmos(ctx, lines, error) && error.find("bad_guide") != error.npos);
    CHECK(lines.size() == 2 && lines.front().a == float3(0) && lines.back().b == float3(1, 1, 0));
    CHECK(scripts->BuildGizmos(ctx, lines, error) && error.empty() && lines.size() == 2 && history.Step(true) == redo);
    CHECK(!scripts->Run(2, ctx, history, error) && error.find("expired") != error.npos);
    ++ctx.generation;
    CHECK(!scripts->Run(3, ctx, history, error) && error.find("no longer") != error.npos);
    std::vector<PanelItem> items;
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

    TestConsole(scripts, path);
    TestTriLight(argv[3], folder, scripts);
    CHECK(fs::remove(entry, ec));
    CHECK(fs::remove(folder / "settings.lua", ec));
    CHECK(fs::remove(folder, ec));
}
