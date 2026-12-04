#include "ScriptPackage.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace Editor
{
    namespace
    {
        constexpr char selectionType[] = "foundation.selection", documentType[] = "foundation.document",
                       lightType[] = "foundation.Light", txType[] = "foundation.transaction",
                       uiType[] = "foundation.ui", gizmoType[] = "foundation.gizmo", objectType[] = "foundation.object",
                       servicesType[] = "foundation.services", transportType[] = "foundation.timeline.transport";
        struct ObjectRef
        {
            uint64_t invocation;
            int node;
        };
        enum Registration
        {
            Command,
            Panel,
            Gizmo,
            Inspector
        };
        char packageKey;

        template <class T>
        void Push(lua_State* L, const char* type, T value)
        {
            static_assert(std::is_trivially_copyable_v<T>);
            auto* data = lua_newuserdatauv(L, sizeof(T), 0);
            std::memcpy(data, &value, sizeof(T));
            luaL_setmetatable(L, type);
        }
        void Type(lua_State* L, const char* name, const luaL_Reg* methods)
        {
            luaL_newmetatable(L, name);
            lua_newtable(L);
            luaL_setfuncs(L, methods, 0);
            lua_setfield(L, -2, "__index");
            lua_pushboolean(L, false);
            lua_setfield(L, -2, "__metatable");
            lua_pop(L, 1);
        }
        const char* Name(lua_State* L, int argument)
        {
            size_t length;
            const char* name = luaL_checklstring(L, argument, &length);
            luaL_argcheck(L, length && std::strlen(name) == length, argument, "expected a nonempty name");
            return name;
        }
    } // namespace

    struct ScriptPackage::Bindings
    {
        static ScriptPackage& Host(lua_State* L)
        {
            lua_rawgetp(L, LUA_REGISTRYINDEX, &packageKey);
            auto* host = static_cast<ScriptPackage*>(lua_touserdata(L, -1));
            lua_pop(L, 1);
            return *host;
        }
        static ScriptPackage& Active(lua_State* L, const char* type)
        {
            auto& host = Host(L);
            auto token = *static_cast<uint64_t*>(luaL_checkudata(L, 1, type));
            uint64_t expected = type == txType ? host.transaction : host.invocation;
            if (!host.context || token != expected)
                luaL_error(L, "expired %s", type);
            return host;
        }
        static ScriptLightRef Light(lua_State* L, int index)
        {
            return *static_cast<ScriptLightRef*>(luaL_checkudata(L, index, lightType));
        }
        static SceneLight& Property(lua_State* L, int index)
        {
            auto* ctx = Host(L).context;
            auto ref = Light(L, index);
            auto* light = ctx ? ref.Resolve(ctx->scene, ctx->generation) : nullptr;
            if (!light)
                luaL_error(L, "light is no longer in this document");
            if (std::strcmp(Name(L, index + 1), "power"))
                luaL_error(L, "unknown Light property");
            return *light;
        }
        static int ComponentOf(lua_State* L, ScriptPackage& host, int node)
        {
            if (std::strcmp(Name(L, 2), "Light"))
                return luaL_error(L, "unknown component type");
            for (auto& light : host.context->scene.lights)
                if (light.node == node && light.documentID)
                {
                    Push(L, lightType, ScriptLightRef{host.context->generation, light.documentID});
                    return 1;
                }
            lua_pushnil(L);
            return 1;
        }
        static int Component(lua_State* L)
        {
            auto& host = Active(L, selectionType);
            return ComponentOf(L, host, host.context->selected);
        }
        static int ObjectComponent(lua_State* L)
        {
            auto& host = Active(L, objectType);
            return ComponentOf(L, host, static_cast<ObjectRef*>(lua_touserdata(L, 1))->node);
        }
        static int ChildWithTag(lua_State* L)
        {
            auto& host = Active(L, objectType);
            auto& scene = host.context->scene;
            int parent = static_cast<ObjectRef*>(lua_touserdata(L, 1))->node;
            const char* tag = Name(L, 2);
            for (int i : scene.order)
                if (scene.nodes[i].parent == parent && scene.nodes[i].tag == tag)
                {
                    Push(L, objectType, ObjectRef{host.invocation, i});
                    return 1;
                }
            lua_pushnil(L);
            return 1;
        }
        static int FindService(lua_State* L)
        {
            auto& host = Active(L, servicesType);
            const char* name = Name(L, 2);
            auto version = luaL_checkinteger(L, 3);
            if (host.context->transport && !std::strcmp(name, "timeline.transport") && version == 1)
                Push(L, transportType, host.invocation);
            else
                lua_pushnil(L);
            return 1;
        }
        static TimelineTransport& Transport(lua_State* L, bool writing)
        {
            auto& host = Active(L, transportType);
            if (writing && (host.drawing || host.overlay || host.transaction))
                luaL_error(L, "change Timeline transport from a command outside a document edit");
            return *host.context->transport;
        }
        static int Play(lua_State* L)
        {
            Transport(L, true).playing = true;
            return 0;
        }
        static int Pause(lua_State* L)
        {
            Transport(L, true).playing = false;
            return 0;
        }
        static int Time(lua_State* L)
        {
            lua_pushnumber(L, Transport(L, false).time);
            return 1;
        }
        static int Seek(lua_State* L)
        {
            auto& transport = Transport(L, true);
            double seconds = luaL_checknumber(L, 2);
            luaL_argcheck(L, std::isfinite(seconds), 2, "expected finite seconds");
            transport.Seek(seconds);
            return 0;
        }
        static int ReadLight(lua_State* L)
        {
            auto& light = Property(L, 1);
            lua_pushnumber(L, Host(L).ReadPower(light));
            return 1;
        }
        static int Position(lua_State* L)
        {
            const auto& ctx = *Active(L, selectionType).context;
            if (ctx.selected >= 0 && size_t(ctx.selected) < ctx.scene.nodes.size())
                ScriptScene::PushPosition(L, float3(ctx.scene.nodes[ctx.selected].OriginWorld()[3]));
            else
                lua_pushnil(L);
            return 1;
        }
        static int Nodes(lua_State* L)
        {
            auto& host = Active(L, documentType);
            ScriptScene::PushTaggedNodes(L, host.context->scene, Name(L, 2));
            return 1;
        }
        static int ReadTree(lua_State* L)
        {
            ScriptScene::ReadTree(L, 1, Host(L).edits.back().nodes);
            return 0;
        }
        static int CreateNode(lua_State* L)
        {
            auto& nodes = Active(L, txType).edits.back().nodes;
            size_t start = nodes.size();
            lua_pushcfunction(L, ReadTree);
            lua_pushvalue(L, 2);
            if (lua_pcall(L, 1, 0, 0) != LUA_OK)
            {
                nodes.resize(start);
                return lua_error(L);
            }
            return 0;
        }
        static int Polyline(lua_State* L)
        {
            auto& host = Active(L, gizmoType);
            ScriptScene::ReadPolyline(L, host.points, *host.overlay);
            return 0;
        }
        static int Get(lua_State* L)
        {
            auto& host = Active(L, txType);
            auto& light = Property(L, 2);
            lua_pushnumber(L, host.ReadPower(light));
            return 1;
        }
        static int Set(lua_State* L)
        {
            auto& host = Active(L, txType);
            auto& light = Property(L, 2);
            double power = luaL_checknumber(L, 4);
            if (!(power >= 0 && power <= std::numeric_limits<float>::max()))
                return luaL_error(L, "Light.power must be finite and nonnegative");
            auto& writes = host.edits.back().writes;
            for (auto& write : writes)
                if (write.light.id == light.documentID)
                {
                    write.power = float(power);
                    return 0;
                }
            writes.push_back({Light(L, 2), float(power)});
            return 0;
        }
        static int EditDocument(lua_State* L)
        {
            auto& host = Active(L, documentType);
            if (host.drawing || host.overlay)
                return luaL_error(L, "run document edits from a command");
            if (host.transaction)
                return luaL_error(L, "a document edit is already active");
            const char* label = Name(L, 2);
            luaL_checktype(L, 3, LUA_TFUNCTION);
            lua_pushvalue(L, 3);
            auto token = ++host.serial;
            Push(L, txType, token);
            host.edits.push_back({label, {}, {}});
            host.transaction = token;
            // Let Lua catch an edit error inside a command while discarding that edit's staged writes.
            int result = lua_pcall(L, 1, 0, 0);
            host.transaction = 0;
            if (result != LUA_OK)
            {
                host.edits.pop_back();
                return lua_error(L);
            }
            return 0;
        }
        static int Text(lua_State* L)
        {
            auto& host = Active(L, uiType);
            size_t size;
            const char* text = luaL_checklstring(L, 2, &size);
            host.drawing->push_back({std::string(text, size)});
            return 0;
        }
        static int CommandButton(lua_State* L)
        {
            auto& host = Active(L, uiType);
            const char* id = Name(L, 2);
            for (size_t i = 0; i < host.commands.size(); ++i)
                if (host.commands[i].id == id)
                {
                    host.drawing->push_back({{}, int(i)});
                    return 0;
                }
            return luaL_error(L, "unknown command '%s'", id);
        }
        static int PropertyControl(lua_State* L)
        {
            auto& host = Active(L, uiType);
            const char* label = Name(L, 2);
            Property(L, 3);
            host.drawing->push_back({label, -1, Light(L, 3)});
            return 0;
        }
        static int Register(lua_State* L)
        {
            auto& host = Host(L);
            if (!host.registering)
                return luaL_error(L, "register callbacks on package load");
            auto kind = lua_tointeger(L, lua_upvalueindex(1));
            int function = kind == Gizmo ? 2 : 3;
            const char* id = Name(L, 1);
            const char* title = "";
            const char* tag = nullptr;
            if (kind == Inspector)
            {
                luaL_checktype(L, 2, LUA_TTABLE);
                lua_getfield(L, 2, "tag");
                tag = Name(L, -1);
                lua_getfield(L, 2, "title");
                title = Name(L, -1);
            }
            else if (kind != Gizmo)
                title = Name(L, 2);
            luaL_checktype(L, function, LUA_TFUNCTION);
            auto same = [id](const ScriptAction& action) { return action.id == id; };
            if (std::ranges::any_of(host.commands, same) || std::ranges::any_of(host.panels, same) ||
                std::ranges::any_of(host.gizmos, same) || std::ranges::any_of(host.inspectors, same))
                return luaL_error(L, "duplicate registration '%s'", id);
            lua_pushvalue(L, function);
            int ref = luaL_ref(L, LUA_REGISTRYINDEX);
            if (kind == Inspector)
                host.inspectors.push_back({{id, title, ref}, tag});
            else if (kind == Gizmo)
                host.gizmos.push_back({{id, title, ref}, false});
            else if (kind == Panel)
                host.panels.push_back({{id, title, ref}, false});
            else
                host.commands.push_back({id, title, ref});
            return 0;
        }
        static int Print(lua_State* L)
        {
            int arguments = lua_gettop(L);
            luaL_Buffer buffer;
            luaL_buffinit(L, &buffer);
            for (int i = 1; i <= arguments; ++i)
            {
                if (i > 1)
                    luaL_addchar(&buffer, '\t');
                luaL_tolstring(L, i, nullptr);
                luaL_addvalue(&buffer);
            }
            luaL_pushresult(&buffer);
            size_t length;
            const char* message = lua_tolstring(L, -1, &length);
            LOG(Editor, LogInfo, "[Lua {}] {}", Host(L).ScopeName(), std::string_view(message, length));
            return 0;
        }
        static int Install(lua_State* L)
        {
            lua_pushvalue(L, 1);
            lua_rawsetp(L, LUA_REGISTRYINDEX, &packageKey);
            lua_pushcfunction(L, Print);
            lua_setglobal(L, "print");
            static const luaL_Reg selection[] = {{"component", Component}, {"position", Position}, {}},
                                  document[] = {{"edit", EditDocument}, {"nodes", Nodes}, {}},
                                  light[] = {{"get", ReadLight}, {}},
                                  tx[] = {{"get", Get}, {"set", Set}, {"create_node", CreateNode}, {}},
                                  object[] = {{"child_with_tag", ChildWithTag}, {"component", ObjectComponent}, {}},
                                  services[] = {{"find", FindService}, {}},
                                  transport[] = {{"time", Time}, {"seek", Seek}, {"play", Play}, {"pause", Pause}, {}},
                                  ui[] = {{"text", Text},
                                          {"command", CommandButton},
                                          {"property", PropertyControl},
                                          {}},
                                  gizmo[] = {{"polyline", Polyline}, {}};
            Type(L, selectionType, selection);
            Type(L, documentType, document);
            Type(L, lightType, light);
            Type(L, txType, tx);
            Type(L, uiType, ui);
            Type(L, gizmoType, gizmo);
            Type(L, objectType, object);
            Type(L, servicesType, services);
            Type(L, transportType, transport);
            luaL_getsubtable(L, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
            lua_newtable(L);
            constexpr const char* registrations[] = {"command", "panel", "gizmo", "inspector"};
            for (size_t i = 0; i < std::size(registrations); ++i)
            {
                lua_pushinteger(L, i);
                lua_pushcclosure(L, Register, 1);
                lua_setfield(L, -2, registrations[i]);
            }
            lua_setfield(L, -2, "foundation.editor");
            return 0;
        }
        static void PushContext(lua_State* L, ScriptPackage& host)
        {
            lua_createtable(L, 0, 4);
            Push(L, servicesType, host.invocation);
            lua_setfield(L, -2, "services");
            int selected = host.context->selected;
            if (selected >= 0 && size_t(selected) < host.context->scene.nodes.size())
            {
                Push(L, objectType, ObjectRef{host.invocation, selected});
                lua_setfield(L, -2, "object");
            }
            Push(L, selectionType, host.invocation);
            lua_setfield(L, -2, "selection");
            Push(L, documentType, host.invocation);
            lua_setfield(L, -2, "document");
        }
        static int Dispatch(lua_State* L)
        {
            auto& host = Host(L);
            PushContext(L, host);
            if (host.drawing)
                Push(L, uiType, host.invocation);
            if (host.overlay)
                Push(L, gizmoType, host.invocation);
            lua_call(L, host.drawing || host.overlay ? 2 : 1, 0);
            return 0;
        }
        static int Console(lua_State* L)
        {
            lua_pushcfunction(L, Print);
            lua_insert(L, 1);
            PushContext(L, Host(L));
            lua_call(L, 1, LUA_MULTRET);
            int results = lua_gettop(L) - 1;
            if (results)
                lua_call(L, results, 0);
            return 0;
        }
    };

    SceneLight* ScriptLightRef::Resolve(SceneData& scene, uint64_t documentGeneration) const
    {
        if (id && generation == documentGeneration)
            for (auto& light : scene.lights)
                if (light.documentID == id)
                    return &light;
        return nullptr;
    }
    float ScriptPackage::ReadPower(const SceneLight& light) const
    {
        for (auto edit = edits.rbegin(); edit != edits.rend(); ++edit)
            for (auto& write : edit->writes)
                if (write.light.id == light.documentID)
                    return write.power;
        return light.light.power;
    }
    bool ScriptPackage::Load(std::unique_ptr<ScriptPackage>& active, const char* path, std::string& error)
    {
        auto next = std::make_unique<ScriptPackage>();
        if (!next->vm.Open(path, Bindings::Install, next.get(), error))
            return false;
        next->registering = false;
        if (active && active->Entry() == next->Entry())
            for (auto& panel : next->panels)
                for (const auto& previous : active->panels)
                    if (previous.id == panel.id)
                        panel.open = previous.open;
        active = std::move(next);
        return true;
    }
    bool ScriptPackage::Invoke(const ScriptAction& action, ScriptContext& ctx, std::string& error)
    {
        lua_rawgeti(vm.State(), LUA_REGISTRYINDEX, action.callback);
        return Call(Bindings::Dispatch, action.id.c_str(), ctx, error);
    }
    bool ScriptPackage::Call(lua_CFunction dispatch, const char* name, ScriptContext& ctx, std::string& error)
    {
        context = &ctx;
        invocation = ++serial;
        lua_pushcfunction(vm.State(), dispatch);
        lua_insert(vm.State(), -2);
        bool ok = vm.Call(1, error);
        context = nullptr;
        transaction = 0;
        if (!ok)
            error = (Entry().empty() ? ScopeName() : Entry()) + " [" + name + "]\n" + error;
        return ok;
    }
    bool ScriptPackage::Run(size_t command, ScriptContext& ctx, DocumentHistory& history, std::string& error,
                            int* createdRoot)
    {
        const auto& action = commands.at(command);
        lua_rawgeti(vm.State(), LUA_REGISTRYINDEX, action.callback);
        return RunChunk(Bindings::Dispatch, action.id.c_str(), ctx, history, error, createdRoot);
    }
    bool ScriptPackage::Evaluate(std::string_view source, ScriptContext& ctx, DocumentHistory& history,
                                 std::string& error, int* createdRoot)
    {
        // Supply ctx as a chunk local, leaving the package's globals available across submissions.
        constexpr std::string_view prefix = "local ctx = ...; ", expression = "return ";
        std::string chunk(prefix);
        chunk.append(expression).append(source);
        auto* L = vm.State();
        auto compile = [&] { return luaL_loadbufferx(L, chunk.data(), chunk.size(), "=Console", "t"); };
        int status = compile();
        if (status == LUA_ERRSYNTAX)
        {
            lua_pop(L, 1);
            chunk.erase(prefix.size(), expression.size());
            status = compile();
        }
        if (status != LUA_OK)
        {
            if (createdRoot)
                *createdRoot = -1;
            error = lua_tostring(L, -1);
            lua_pop(L, 1);
            return false;
        }
        return RunChunk(Bindings::Console, "Console", ctx, history, error, createdRoot);
    }
    bool ScriptPackage::RunChunk(lua_CFunction dispatch, const char* name, ScriptContext& ctx, DocumentHistory& history,
                                 std::string& error, int* createdRoot)
    {
        if (createdRoot)
            *createdRoot = -1;
        auto staged = ctx;
        if (!Call(dispatch, name, staged, error))
        {
            edits.clear();
            return false;
        }
        // All writes have been validated in the synchronous callback. Only native data reaches history.
        for (auto& edit : edits)
        {
            SectionMask fields = edit.writes.empty() ? 0 : Fields(Section::Lights);
            int base = int(ctx.scene.nodes.size());
            for (auto& item : edit.nodes)
            {
                int index = int(ctx.scene.nodes.size());
                if (item.node.parent >= 0)
                    item.node.parent += base;
                else if (createdRoot)
                    *createdRoot = index;
                ctx.scene.nodes.push_back(std::move(item.node));
                ctx.scene.order.push_back(index);
                fields |= Fields(Section::Nodes) | Fields(Section::Order);
                if (item.light)
                {
                    ctx.scene.lights.push_back({index, *item.light});
                    fields |= Fields(Section::Lights);
                }
            }
            for (const auto& write : edit.writes)
                for (auto& light : ctx.scene.lights)
                    if (light.documentID == write.light.id)
                    {
                        light.light.power = write.power;
                        break;
                    }
            if (fields)
                history.Commit(ctx.scene, edit.label.c_str(), fields);
        }
        edits.clear();
        ctx.transport = staged.transport;
        return true;
    }
    bool ScriptPackage::Describe(size_t panel, ScriptContext ctx, std::vector<PanelItem>& items, std::string& error)
    {
        return DescribeUI(panels.at(panel), ctx, items, error);
    }
    bool ScriptPackage::DescribeInspector(size_t index, ScriptContext ctx, std::vector<PanelItem>& items,
                                          std::string& error)
    {
        auto& inspector = inspectors.at(index);
        items.clear();
        if (inspector.faulted || ctx.selected < 0 || size_t(ctx.selected) >= ctx.scene.nodes.size() ||
            ctx.scene.nodes[ctx.selected].tag != inspector.tag.c_str())
            return true;
        inspector.faulted = !DescribeUI(inspector, ctx, items, error);
        return !inspector.faulted;
    }
    bool ScriptPackage::DescribeUI(const ScriptAction& action, ScriptContext& ctx, std::vector<PanelItem>& items,
                                   std::string& error)
    {
        items.clear();
        drawing = &items;
        bool ok = Invoke(action, ctx, error);
        drawing = nullptr;
        if (!ok)
            items.clear();
        return ok;
    }
    bool ScriptPackage::BuildGizmos(ScriptContext ctx, std::vector<GizmoLine>& lines, std::string& error)
    {
        lines.clear();
        error.clear();
        overlay = &lines;
        for (auto& gizmo : gizmos)
        {
            if (gizmo.faulted)
                continue;
            auto start = lines.size();
            std::string diagnostic;
            if (!Invoke(gizmo, ctx, diagnostic))
            {
                lines.resize(start);
                gizmo.faulted = true;
                if (!error.empty())
                    error += '\n';
                error += diagnostic;
            }
        }
        overlay = nullptr;
        return error.empty();
    }
} // namespace Editor
