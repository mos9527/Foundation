#include "ScriptPackage.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include "Behaviour.hpp"
#include "Wave.hpp"
#include "LuaLog.hpp"

namespace Editor
{
    namespace
    {
        constexpr char animationType[] = "foundation.editor.animation";
        constexpr char selectionType[] = "foundation.selection", documentType[] = "foundation.document",
                       lightType[] = "foundation.Light", txType[] = "foundation.transaction",
                       uiType[] = "foundation.ui", gizmoType[] = "foundation.gizmo", objectType[] = "foundation.object",
                       servicesType[] = "foundation.services", transportType[] = "foundation.timeline.transport",
                       componentType[] = "foundation.component", assetType[] = "foundation.asset";
        struct ObjectRef
        {
            uint64_t invocation;
            uint64_t id;
        };
        struct DocumentRef
        {
            uint64_t generation, id;
        };
        struct AssetRef
        {
            DocumentRef ref;
            ScriptFieldType type;
            int index;
        };
        enum Registration
        {
            Command,
            Panel,
            ImmediatePanel,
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
        template <class Collection>
        auto ByID(Collection& items, uint64_t id)
        {
            auto it = std::ranges::find(items, id, &Collection::value_type::documentID);
            return it == items.end() ? nullptr : &*it;
        }
        template <class Collection>
        int ResolveIndex(const Collection& items, uint64_t id, int hint)
        {
            if (hint >= 0 && size_t(hint) < items.size() && items[hint].documentID == id)
                return hint;
            auto* item = ByID(items, id);
            return item ? int(item - items.data()) : -1;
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
        static GSLight* ResolveLight(ScriptPackage& host, const ScriptLightRef& ref)
        {
            if (!host.context || host.context->generation != ref.generation)
                return nullptr;
            if (auto* light = ref.Resolve(host.context->scene, ref.generation))
                return &light->light;
            for (auto& edit : host.edits)
                for (auto& item : edit.nodes)
                    if (item.light && item.lightID == ref.id)
                        return &*item.light;
            return nullptr;
        }
        static GSLight& Property(lua_State* L, int index)
        {
            auto ref = Light(L, index);
            auto* light = ResolveLight(Host(L), ref);
            if (!light)
                luaL_error(L, "light is no longer in this document");
            if (std::strcmp(Name(L, index + 1), "power"))
                luaL_error(L, "unknown Light property");
            return *light;
        }
        static uint64_t NodeID(const ScriptContext& ctx, int node)
        {
            return node >= 0 && size_t(node) < ctx.scene.nodes.size() ? ctx.scene.nodes[node].documentID : 0;
        }
        static bool LiveNode(ScriptPackage& host, uint64_t id)
        {
            auto& scene = host.context->scene;
            for (int i : scene.order)
                if (scene.nodes[i].documentID == id)
                    return true;
            for (auto& edit : host.edits)
                for (auto& item : edit.nodes)
                    if (item.node.documentID == id)
                        return true;
            return false;
        }
        static uint64_t ObjectID(lua_State* L, int index)
        {
            auto& host = Host(L);
            auto* obj = static_cast<ObjectRef*>(luaL_checkudata(L, index, objectType));
            if (!host.context || obj->invocation != host.invocation || !LiveNode(host, obj->id))
                luaL_error(L, "expired object");
            return obj->id;
        }
        static ScriptComponent* FindComponent(ScriptPackage& host, uint64_t owner, const char* type)
        {
            auto matches = [&](auto& c) { return c.owner == owner && c.type == type; };
            for (auto& edit : host.edits)
                for (auto& c : edit.added)
                    if (matches(c))
                        return &c;
            auto& components = host.context->scene.components;
            auto i = std::ranges::find_if(components, matches);
            return i == components.end() ? nullptr : &*i;
        }
        static int ComponentOf(lua_State* L, ScriptPackage& host, uint64_t owner)
        {
            const char* type = Name(L, 2);
            if (!std::strcmp(type, "Light"))
            {
                for (auto& light : host.context->scene.lights)
                    if (NodeID(*host.context, light.node) == owner && light.documentID)
                    {
                        Push(L, lightType, ScriptLightRef{host.context->generation, light.documentID});
                        return 1;
                    }
                for (auto& edit : host.edits)
                    for (auto& item : edit.nodes)
                        if (item.node.documentID == owner && item.light)
                        {
                            Push(L, lightType, ScriptLightRef{host.context->generation, item.lightID});
                            return 1;
                        }
            }
            else if (auto* c = FindComponent(host, owner, type))
            {
                Push(L, componentType, DocumentRef{host.context->generation, c->documentID});
                return 1;
            }
            lua_pushnil(L);
            return 1;
        }
        static int Component(lua_State* L)
        {
            auto& host = Active(L, selectionType);
            return ComponentOf(L, host, NodeID(*host.context, host.context->selected));
        }
        static int ObjectByID(lua_State* L)
        {
            auto& host = Active(L, documentType);
            auto id = uint64_t(luaL_checkinteger(L, 2));
            if (id && LiveNode(host, id))
                Push(L, objectType, ObjectRef{host.invocation, id});
            else
                lua_pushnil(L);
            return 1;
        }
        static int ObjectIdentity(lua_State* L)
        {
            lua_pushinteger(L, lua_Integer(ObjectID(L, 1)));
            return 1;
        }
        static int ObjectComponent(lua_State* L)
        {
            auto& host = Active(L, objectType);
            return ComponentOf(L, host, ObjectID(L, 1));
        }
        static int ChildWithTag(lua_State* L)
        {
            auto& host = Active(L, objectType);
            auto& scene = host.context->scene;
            uint64_t parent = ObjectID(L, 1);
            const char* tag = Name(L, 2);
            for (int i : scene.order)
                if (NodeID(*host.context, scene.nodes[i].parent) == parent && scene.nodes[i].tag == tag)
                {
                    Push(L, objectType, ObjectRef{host.invocation, scene.nodes[i].documentID});
                    return 1;
                }
            for (auto& edit : host.edits)
                for (auto& item : edit.nodes)
                    if (item.node.parent >= 0 && edit.nodes[item.node.parent].node.documentID == parent &&
                        item.node.tag == tag)
                    {
                        Push(L, objectType, ObjectRef{host.invocation, item.node.documentID});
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
            auto& t = Transport(L, true);
            t.contributing = t.playing = true;
            return 0;
        }
        static int Stop(lua_State* L)
        {
            auto& t = Transport(L, true);
            t.time = std::clamp(t.rewind, t.begin, t.end);
            t.playing = t.contributing = false;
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
        static int Range(lua_State* L)
        {
            auto& state = Transport(L, false);
            lua_pushnumber(L, state.begin);
            lua_pushnumber(L, state.end);
            return 2;
        }
        static int Playing(lua_State* L)
        {
            lua_pushboolean(L, Transport(L, false).playing);
            return 1;
        }
        static int Looping(lua_State* L)
        {
            bool set = !lua_isnoneornil(L, 2);
            auto& state = Transport(L, set);
            if (set)
            {
                luaL_checktype(L, 2, LUA_TBOOLEAN);
                state.looping = lua_toboolean(L, 2);
            }
            lua_pushboolean(L, state.looping);
            return 1;
        }
        static int ReadLight(lua_State* L)
        {
            auto& light = Property(L, 1);
            lua_pushnumber(L, Host(L).ReadPower(Light(L, 1).id, light.power));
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
            auto& scene = host.context->scene;
            const char* tag = Name(L, 2);
            lua_newtable(L);
            int count = 0;
            for (int i : scene.order)
            {
                const auto& node = scene.nodes[i];
                if (node.tag != tag)
                    continue;
                ScriptScene::PushNode(L, node);
                Push(L, objectType, ObjectRef{host.invocation, node.documentID});
                lua_setfield(L, -2, "object");
                if (node.parent >= 0)
                {
                    ScriptScene::PushNode(L, scene.nodes[node.parent]);
                    lua_setfield(L, -2, "parent");
                }
                lua_rawseti(L, -2, ++count);
            }
            return 1;
        }
        static int LightNode(lua_State* L)
        {
            auto* ctx = Host(L).context;
            auto* light = ctx ? Light(L, 1).Resolve(ctx->scene, ctx->generation) : nullptr;
            if (light)
                ScriptScene::PushNode(L, ctx->scene.nodes[light->node]);
            else
                lua_pushnil(L);
            return 1;
        }
        static int ReadTree(lua_State* L)
        {
            ScriptScene::ReadTree(L, 1, Host(L).edits.back().nodes);
            return 0;
        }
        static int CreateNode(lua_State* L)
        {
            auto& host = Active(L, txType);
            auto& nodes = host.edits.back().nodes;
            size_t start = nodes.size();
            lua_pushcfunction(L, ReadTree);
            lua_pushvalue(L, 2);
            if (lua_pcall(L, 1, 0, 0) != LUA_OK)
            {
                nodes.resize(start);
                return lua_error(L);
            }
            for (size_t i = start; i < nodes.size(); ++i)
            {
                nodes[i].node.documentID = host.history->AllocateID();
                if (nodes[i].light)
                    nodes[i].lightID = host.history->AllocateID();
            }
            Push(L, objectType, ObjectRef{host.invocation, nodes[start].node.documentID});
            return 1;
        }
        static int IKGuides(lua_State* L)
        {
            auto& host = Active(L, gizmoType);
            auto& ctx = *host.context;
            auto& scene = ctx.scene;
            lua_newtable(L);
            int count = 0;
            for (auto& k : scene.constraints)
            {
                if (!k.sampled || ctx.selected < 0 ||
                    (scene.AnimatorFor(ctx.selected) != scene.AnimatorFor(k.root) && ctx.selected != k.target &&
                     ctx.selected != k.pole))
                    continue;
                lua_newtable(L);
                auto point = [&](const char* name, float3 p)
                {
                    ScriptScene::PushPosition(L, p);
                    lua_setfield(L, -2, name);
                };
                point("root", k.start);
                point("target", k.point);
                point("before", k.beforeEnd);
                point("tip", k.afterEnd);
                if (k.middle >= 0)
                {
                    point("elbow", k.afterMid);
                    point("before_elbow", k.beforeMid);
                    if (k.usePole)
                        point("pole", k.bend);
                }
                lua_pushboolean(L, k.reachable);
                lua_setfield(L, -2, "reachable");
                lua_pushnumber(L, k.weight);
                lua_setfield(L, -2, "weight");
                lua_rawseti(L, -2, ++count);
            }
            return 1;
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
            if (luaL_testudata(L, 2, componentType))
                return ReadField(L, 2);
            auto& light = Property(L, 2);
            lua_pushnumber(L, host.ReadPower(Light(L, 2).id, light.power));
            return 1;
        }
        static int Set(lua_State* L)
        {
            auto& host = Active(L, txType);
            if (luaL_testudata(L, 2, componentType))
                return WriteField(L, host);
            Property(L, 2);
            auto ref = Light(L, 2);
            double power = luaL_checknumber(L, 4);
            if (!(power >= 0 && power <= std::numeric_limits<float>::max()))
                return luaL_error(L, "Light.power must be finite and nonnegative");
            auto& writes = host.edits.back().writes;
            for (auto& write : writes)
                if (write.light.id == ref.id)
                {
                    write.power = float(power);
                    return 0;
                }
            writes.push_back({ref, float(power)});
            return 0;
        }
        static int Mixer(lua_State* L)
        {
            auto& host = Host(L);
            auto owner = ObjectID(L, 1);
            auto* component = FindComponent(host, owner, "Animator");
            if (!component)
                return 0;
            auto& scene = host.context->scene;
            auto* settings = &component->mixer;
            for (auto& edit : host.edits)
                for (auto& write : edit.mixers)
                    if (write.component == component->documentID)
                        settings = &write.settings;
            auto integer = [&](const char* key, uint64_t value)
            {
                lua_pushinteger(L, lua_Integer(value));
                lua_setfield(L, -2, key);
            };
            auto number = [&](const char* key, float value)
            {
                lua_pushnumber(L, value);
                lua_setfield(L, -2, key);
            };
            auto flag = [&](const char* key, bool value)
            {
                lua_pushboolean(L, value);
                lua_setfield(L, -2, key);
            };
            auto text = [&](const char* key, const String& value)
            {
                lua_pushstring(L, value.c_str());
                lua_setfield(L, -2, key);
            };
            lua_newtable(L);
            integer("id", component->documentID);
            integer("generation", host.context->generation);
            lua_newtable(L);
            int count = 0;
            for (int i : scene.order)
            {
                auto& n = scene.nodes[i];
                if (n.documentID == owner)
                {
                    lua_pushstring(L, n.name.c_str());
                    lua_setfield(L, -3, "name");
                }
                int root = scene.AnimatorFor(i);
                if (!n.joint || root < 0 || scene.nodes[root].documentID != owner)
                    continue;
                lua_newtable(L);
                integer("id", n.documentID);
                text("name", n.name);
                if (n.parent >= 0 && scene.nodes[n.parent].joint)
                {
                    int upper = scene.nodes[n.parent].parent;
                    if (upper >= 0 && scene.AnimatorFor(upper) == root && scene.nodes[upper].joint)
                    {
                        text("upper", scene.nodes[upper].name);
                        text("middle", scene.nodes[n.parent].name);
                    }
                }
                lua_rawseti(L, -2, ++count);
            }
            lua_setfield(L, -2, "bones");
            lua_newtable(L);
            count = 0;
            for (size_t i = 0; i < scene.clips.size(); ++i)
                if (scene.AnimatorClip(owner, int(i)) == int(i))
                {
                    lua_newtable(L);
                    integer("id", scene.clips[i].documentID);
                    text("name", scene.clips[i].name);
                    lua_rawseti(L, -2, ++count);
                }
            lua_setfield(L, -2, "clips");
            lua_newtable(L);
            count = 0;
            for (auto& n : settings->tree)
            {
                lua_newtable(L);
                if (n.parameter.empty())
                    integer("clip", n.clip);
                else
                {
                    text("parameter", n.parameter);
                    number("value", n.value);
                }
                lua_rawseti(L, -2, ++count);
            }
            lua_setfield(L, -2, "tree");
            lua_newtable(L);
            count = 0;
            for (auto& l : settings->layers)
            {
                lua_newtable(L);
                text("name", l.name);
                integer("clip", l.clip);
                number("weight", l.weight);
                flag("additive", l.additive);
                flag("first_frame", l.firstFrame);
                lua_newtable(L);
                int j = 0;
                for (auto& b : l.mask)
                {
                    lua_newtable(L);
                    integer("bone", b.bone);
                    number("weight", b.weight);
                    flag("children", b.children);
                    lua_rawseti(L, -2, ++j);
                }
                lua_setfield(L, -2, "mask");
                lua_rawseti(L, -2, ++count);
            }
            lua_setfield(L, -2, "layers");
            lua_newtable(L);
            count = 0;
            for (auto& k : settings->constraints)
            {
                lua_newtable(L);
                text("name", k.name);
                integer("joint", k.joint);
                integer("target", k.target);
                integer("pole", k.pole);
                integer("axis", k.axis);
                number("weight", k.weight);
                lua_rawseti(L, -2, ++count);
            }
            lua_setfield(L, -2, "ik");
            if (lua_toboolean(L, 2))
            {
                lua_newtable(L);
                count = 0;
                for (int i : scene.order)
                {
                    auto& node = scene.nodes[i];
                    lua_newtable(L);
                    integer("id", node.documentID);
                    text("name", node.name);
                    lua_rawseti(L, -2, ++count);
                }
                lua_setfield(L, -2, "nodes");
            }
            return 1;
        }

        static int SetMixer(lua_State* L)
        {
            auto& host = Active(L, txType);
            auto owner = ObjectID(L, 2);
            auto* c = FindComponent(host, owner, "Animator");
            if (!c)
                return luaL_error(L, "Add an Animator first");
            luaL_checktype(L, 3, LUA_TTABLE);
            auto& mixer = host.mixerScratch;
            mixer = {};
            auto get = [&](const char* key)
            {
                lua_pushstring(L, key);
                return lua_rawget(L, -2);
            };
            auto id = [&](const char* key)
            {
                get(key);
                auto v = luaL_checkinteger(L, -1);
                lua_pop(L, 1);
                return uint64_t(v);
            };
            auto value = [&](const char* key)
            {
                get(key);
                float v = float(luaL_checknumber(L, -1));
                lua_pop(L, 1);
                return v;
            };
            auto flag = [&](const char* key)
            {
                get(key);
                luaL_checktype(L, -1, LUA_TBOOLEAN);
                bool v = lua_toboolean(L, -1);
                lua_pop(L, 1);
                return v;
            };
            auto list = [&](const char* key, size_t limit, auto append)
            {
                get(key);
                luaL_checktype(L, -1, LUA_TTABLE);
                size_t count = lua_rawlen(L, -1);
                if (count > limit)
                    luaL_error(L, "Too many entries in %s", key);
                for (size_t i = 1; i <= count; ++i)
                {
                    lua_rawgeti(L, -1, i);
                    luaL_checktype(L, -1, LUA_TTABLE);
                    append();
                    lua_pop(L, 1);
                }
                lua_pop(L, 1);
            };
            lua_settop(L, 3);
            list("tree", 63,
                 [&]
                 {
                     auto& n = mixer.tree.emplace_back();
                     if (get("parameter") == LUA_TNIL)
                     {
                         lua_pop(L, 1);
                         n.clip = id("clip");
                     }
                     else
                     {
                         n.parameter = Name(L, -1);
                         lua_pop(L, 1);
                         n.value = value("value");
                     }
                 });
            list("layers", 32,
                 [&]
                 {
                     auto& l = mixer.layers.emplace_back();
                     get("name");
                     l.name = Name(L, -1);
                     lua_pop(L, 1);
                     l.clip = id("clip");
                     l.weight = value("weight");
                     l.additive = flag("additive");
                     l.firstFrame = flag("first_frame");
                     list("mask", host.context->scene.nodes.size(),
                          [&] { l.mask.push_back({id("bone"), value("weight"), flag("children")}); });
                 });
            bool hasIK = get("ik") != LUA_TNIL;
            lua_pop(L, 1);
            if (hasIK)
                list("ik", 64,
                     [&]
                     {
                         auto& k = mixer.constraints.emplace_back();
                         get("name");
                         k.name = Name(L, -1);
                         lua_pop(L, 1);
                         k.joint = id("joint");
                         k.target = id("target");
                         k.pole = id("pole");
                         auto axis = id("axis");
                         if (axis > 6)
                             luaL_error(L, "Invalid aim axis");
                         k.axis = int(axis);
                         k.weight = value("weight");
                     });
            else
                mixer.constraints = c->mixer.constraints;
            if (auto issue = host.context->scene.MixerError(owner, mixer))
                return luaL_error(L, "%s", issue);
            host.edits.back().mixers.push_back({c->documentID, std::move(mixer)});
            return 0;
        }

        static int EditDocument(lua_State* L)
        {
            auto& host = Active(L, documentType);
            if (host.drawing || host.overlay || host.context->animation)
                return luaL_error(L, "run document edits from a command");
            if (host.context->readOnly)
                return luaL_error(L,
                                  host.immediate ? "document is read-only during this panel callback"
                                                 : "Stop Play to edit the authored document");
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
            if (lua_istable(L, 3))
            {
                static const char* const names[] = {"intensity_scale", "type", "size", nullptr};
                auto property = ScriptLightGroup::Property(luaL_checkoption(L, 4, nullptr, names));
                size_t count = lua_rawlen(L, 3);
                // Validate before adding a row. A callback can catch a bad argument with pcall.
                for (size_t i = 1; i <= count; ++i)
                {
                    lua_rawgeti(L, 3, i);
                    auto ref = Light(L, -1);
                    if (!ref.Resolve(host.context->scene, host.context->generation))
                        return luaL_error(L, "light group target is no longer in this document");
                    lua_pop(L, 1);
                }
                ScriptLightGroup group{property};
                for (size_t i = 1; i <= count; ++i)
                {
                    lua_rawgeti(L, 3, i);
                    auto ref = Light(L, -1);
                    if (std::ranges::find(group.targets, ref.id, &ScriptLightRef::id) == group.targets.end())
                        group.targets.push_back(ref);
                    lua_pop(L, 1);
                }
                if (group.Read(host.context->scene, host.context->generation).available)
                    host.drawing->push_back({.text = label, .lightGroup = std::move(group)});
                return 0;
            }
            if (luaL_testudata(L, 3, componentType))
            {
                auto& c = Instance(L, 3);
                auto& f = Field(L, c, 4);
                host.drawing->push_back({.text = label, .component = c.documentID, .field = f.name});
                return 0;
            }
            Property(L, 3);
            host.drawing->push_back({label, -1, Light(L, 3)});
            return 0;
        }
        static int DistanceControl(lua_State* L)
        {
            auto& host = Active(L, uiType);
            const char* label = Name(L, 2);
            auto& ctx = *host.context;
            int pivot = ResolveIndex(ctx.scene.nodes, ObjectID(L, 3), -1);
            luaL_checktype(L, 4, LUA_TTABLE);
            float low = float(luaL_checknumber(L, 5)), high = float(luaL_checknumber(L, 6));
            if (!(low > 0 && high > low && std::isfinite(high)))
                return luaL_error(L, "distance slider requires finite positive increasing bounds");
            // Validate on the Lua stack first. A caught argument error must leave the panel intact.
            size_t count = lua_rawlen(L, 4);
            if (count > INT_MAX - 2)
                return luaL_error(L, "too many slider targets");
            luaL_checkstack(L, int(count) + 2, "distance slider targets");
            int base = lua_gettop(L);
            for (size_t i = 1; i <= count; ++i)
            {
                lua_rawgeti(L, 4, i);
                int node;
                if (auto* ref = static_cast<ScriptLightRef*>(luaL_testudata(L, -1, lightType)))
                {
                    auto* light = ref->Resolve(ctx.scene, ctx.generation);
                    if (!light)
                        return luaL_error(L, "distance target is no longer in this document");
                    node = light->node;
                }
                else
                    node = ResolveIndex(ctx.scene.nodes, ObjectID(L, -1), -1);
                lua_pop(L, 1);
                lua_pushinteger(L, node);
            }
            std::vector<int> nodes;
            for (int i = base + 1; i <= lua_gettop(L); ++i)
            {
                int node = int(lua_tointeger(L, i));
                if (std::ranges::find(nodes, node) == nodes.end())
                    nodes.push_back(node);
            }
            auto& item = host.drawing->emplace_back();
            item.text = label;
            auto& slider = item.distance.emplace();
            slider.minimum = low;
            slider.maximum = high;
            slider.Measure(ctx.scene, pivot, nodes);
            return 0;
        }
        static ScriptFieldType FieldType(lua_State* L, int index)
        {
            luaL_checktype(L, index, LUA_TSTRING);
            const char* name = Name(L, index);
            auto it = std::ranges::find(scriptFieldTypes, StringView(name));
            if (it == std::end(scriptFieldTypes))
                luaL_error(L, "unknown field type '%s'", name);
            return ScriptFieldType(it - std::begin(scriptFieldTypes));
        }
        static int DeclareComponent(lua_State* L)
        {
            auto& host = Host(L);
            if (!host.registering)
                return luaL_error(L, "declare components on package load");
            const char* type = Name(L, 1);
            if (!std::strcmp(type, "Light") || std::string_view(type) == "Armature" ||
                std::string_view(type) == "Animator" || IsCollider(type) || std::string_view(type) == "RigidBody" ||
                std::string_view(type) == "LuaBehaviour" || std::string_view(type) == "AudioPlayer" ||
                std::ranges::find(host.schemas, type, &ScriptComponent::type) != host.schemas.end())
                return luaL_error(L, "duplicate component type '%s'", type);
            luaL_checktype(L, 2, LUA_TTABLE);
            // Validate before publishing a schema. A package may catch a declaration error.
            lua_pushnil(L);
            while (lua_next(L, 2))
            {
                luaL_checktype(L, -2, LUA_TSTRING);
                Name(L, -2);
                FieldType(L, -1);
                lua_pop(L, 1);
            }
            auto& schema = host.schemas.emplace_back();
            schema.type = type;
            lua_pushnil(L);
            while (lua_next(L, 2))
            {
                schema.fields.push_back({.name = lua_tostring(L, -2), .type = FieldType(L, -1)});
                lua_pop(L, 1);
            }
            std::ranges::sort(schema.fields, {}, &ScriptField::name);
            return 0;
        }
        static int AddComponent(lua_State* L)
        {
            auto& host = Active(L, txType);
            auto owner = ObjectID(L, 2);
            const char* type = Name(L, 3);
            auto schema = std::ranges::find(host.schemas, type, &ScriptComponent::type);
            bool behaviour = std::string_view(type) == "LuaBehaviour";
            if (IsCollider(type) &&
                (FindComponent(host, owner, "BoxCollider") || FindComponent(host, owner, "SphereCollider")))
                return luaL_error(L, "object already has a collider");
            if (!behaviour && FindComponent(host, owner, type))
                return luaL_error(L, "object already has component '%s'", type);
            if (behaviour && (!host.context->library || !lua_isstring(L, 4)))
                return luaL_error(L, "LuaBehaviour requires a project script asset ID");
            if (schema == host.schemas.end() && !behaviour && !IsCollider(type) &&
                std::string_view(type) != "AudioPlayer" && std::string_view(type) != "RigidBody" &&
                std::string_view(type) != "Timeline" && std::string_view(type) != "Armature" &&
                std::string_view(type) != "Animator")
                return luaL_error(L, "undeclared component '%s'", type);
            bool ok = true;
            {
                ScriptComponent added;
                if (behaviour)
                {
                    String error;
                    ok = MakeBehaviour(*host.context->library, lua_tostring(L, 4), added, error);
                    if (!ok)
                        lua_pushstring(L, error.c_str());
                }
                else
                {
                    if (std::string_view(type) == "Armature")
                    {
                        added = host.context->scene.DefaultArmature(owner);
                        ok = !added.type.empty();
                        if (!ok)
                            lua_pushliteral(L, "Armature requires a skinned mesh with a common root");
                    }
                    else if (std::string_view(type) == "AudioPlayer")
                        added = AudioComponent();
                    else if (std::string_view(type) == "Animator")
                        added = AnimatorComponent();
                    else if (std::string_view(type) == "Timeline")
                        added.type = type;
                    else
                        added = schema == host.schemas.end() ? PhysicsComponent(type) : *schema;
                }
                if (ok)
                    host.edits.back().added.push_back(std::move(added));
            }
            if (!ok)
                return lua_error(L);
            auto& c = host.edits.back().added.back();
            c.owner = owner;
            c.documentID = host.history->AllocateID();
            if (c.type == "Timeline")
                c.timeline.sequence = host.history->AllocateID();
            Push(L, componentType, DocumentRef{host.context->generation, c.documentID});
            return 1;
        }
        static ScriptComponent& Instance(lua_State* L, int index)
        {
            auto& host = Host(L);
            auto ref = *static_cast<DocumentRef*>(luaL_checkudata(L, index, componentType));
            if (host.context && host.context->generation == ref.generation)
            {
                if (auto* c = ByID(host.context->scene.components, ref.id))
                    return *c;
                for (auto& edit : host.edits)
                    if (auto* c = ByID(edit.added, ref.id))
                        return *c;
            }
            luaL_error(L, "component is no longer in this document");
            std::abort();
        }
        static const ScriptField& Field(lua_State* L, const ScriptComponent& c, int index)
        {
            const char* name = Name(L, index);
            auto& edits = Host(L).edits;
            for (auto edit = edits.rbegin(); edit != edits.rend(); ++edit)
                for (auto w = edit->fields.rbegin(); w != edit->fields.rend(); ++w)
                    if (w->component == c.documentID && w->field.name == name)
                        return w->field;
            auto it = std::ranges::find(c.fields, name, &ScriptField::name);
            if (it == c.fields.end())
                luaL_error(L, "unknown field '%s.%s'", c.type.c_str(), name);
            return *it;
        }
        static uint64_t AssetID(const SceneData& scene, ScriptFieldType type, lua_Integer index)
        {
            if (index >= 1)
            {
                if (type == ScriptFieldType::Mesh && uint64_t(index) <= scene.meshes.size())
                    return scene.meshes[size_t(index - 1)].documentID;
                if (type == ScriptFieldType::Clip && uint64_t(index) <= scene.clips.size() &&
                    scene.clips[size_t(index - 1)].issue.empty())
                    return scene.clips[size_t(index - 1)].documentID;
            }
            return 0;
        }
        static int AssetIndex(const SceneData& scene, ScriptFieldType type, uint64_t id, int& hint)
        {
            hint = type == ScriptFieldType::Mesh ? ResolveIndex(scene.meshes, id, hint)
                                                 : ResolveIndex(scene.clips, id, hint);
            if (type == ScriptFieldType::Clip && hint >= 0 && !scene.clips[hint].issue.empty())
                return 0;
            return hint + 1;
        }
        static int Asset(lua_State* L)
        {
            auto& ctx = *Active(L, documentType).context;
            auto type = FieldType(L, 2);
            if (type != ScriptFieldType::Mesh && type != ScriptFieldType::Clip)
                return luaL_error(L, "expected Mesh or Clip");
            auto index = luaL_checkinteger(L, 3);
            auto id = AssetID(ctx.scene, type, index);
            if (id)
                Push(L, assetType, AssetRef{{ctx.generation, id}, type, int(index - 1)});
            else
                lua_pushnil(L);
            return 1;
        }
        static int Index(lua_State* L)
        {
            auto* ctx = Host(L).context;
            auto* asset = static_cast<AssetRef*>(luaL_checkudata(L, 1, assetType));
            int index = ctx && ctx->generation == asset->ref.generation
                ? AssetIndex(ctx->scene, asset->type, asset->ref.id, asset->index)
                : 0;
            if (!index)
                return luaL_error(L, "asset is no longer in this document");
            lua_pushinteger(L, index);
            return 1;
        }
        static int ReadField(lua_State* L, int index)
        {
            auto& host = Host(L);
            auto& c = Instance(L, index);
            auto& f = Field(L, c, index + 1);
            auto generation = host.context->generation;
            switch (f.type)
            {
            case ScriptFieldType::Boolean:
                lua_pushboolean(L, f.boolean);
                return 1;
            case ScriptFieldType::Number:
                lua_pushnumber(L, f.number);
                return 1;
            case ScriptFieldType::String:
                lua_pushlstring(L, f.text.data(), f.text.size());
                return 1;
            case ScriptFieldType::Node:
                if (f.target && LiveNode(host, f.target))
                {
                    Push(L, objectType, ObjectRef{host.invocation, f.target});
                    return 1;
                }
                break;
            case ScriptFieldType::Light:
                {
                    ScriptLightRef ref{generation, f.target, f.targetIndex};
                    if (f.target && ResolveLight(host, ref))
                    {
                        f.targetIndex = ref.index;
                        Push(L, lightType, ref);
                        return 1;
                    }
                    break;
                }
            default:
                if (f.target && AssetIndex(host.context->scene, f.type, f.target, f.targetIndex))
                {
                    Push(L, assetType, AssetRef{{generation, f.target}, f.type, f.targetIndex});
                    return 1;
                }
            }
            lua_pushnil(L);
            lua_pushfstring(L, "%s.%s on node %I: %s %s", c.type.c_str(), f.name.c_str(), lua_Integer(c.owner),
                            f.target ? "missing" : "unbound", scriptFieldTypes[size_t(f.type)]);
            return 2;
        }
        static int GetField(lua_State* L) { return ReadField(L, 1); }
        static int WriteField(lua_State* L, ScriptPackage& host)
        {
            auto& c = Instance(L, 2);
            const auto& f = Field(L, c, 3);
            uint64_t target{};
            size_t size{};
            const char* text = nullptr;
            bool boolean{};
            double number{};
            luaL_checkany(L, 4);
            switch (f.type)
            {
            case ScriptFieldType::Boolean:
                luaL_checktype(L, 4, LUA_TBOOLEAN);
                boolean = lua_toboolean(L, 4);
                break;
            case ScriptFieldType::Number:
                luaL_checktype(L, 4, LUA_TNUMBER);
                number = lua_tonumber(L, 4);
                if (c.type == "AudioPlayer" &&
                    (f.name == "volume" ? !(number >= 0 && number <= 1) : !(number >= .25 && number <= 4)))
                    return luaL_error(L, "Invalid Audio Player %s", f.name.c_str());
                if (c.type == "Animator" && (number < 0 || number > 100))
                    return luaL_error(L, "Animator speed must be between 0 and 100");
                if (IsCollider(c.type) && !(number > 0 && number <= std::numeric_limits<float>::max() / 2))
                    return luaL_error(L, "collider size must be finite and positive");
                if (!std::isfinite(number))
                    return luaL_error(L, "%s.%s requires a finite number", c.type.c_str(), f.name.c_str());
                break;
            case ScriptFieldType::String:
                luaL_checktype(L, 4, LUA_TSTRING);
                text = lua_tolstring(L, 4, &size);
                if (c.type == "AudioPlayer" && f.name == "clip" && size)
                {
                    bool valid = false;
                    if (host.context->library)
                    {
                        auto asset = host.context->library->Find(String(text, size));
                        valid = asset && asset->type == AssetType::Audio;
                    }
                    if (!valid)
                        return luaL_error(L, "Expected a WAV asset ID");
                }
                if (c.type == "RigidBody" && std::string_view(text, size) != "static" &&
                    std::string_view(text, size) != "dynamic" && std::string_view(text, size) != "kinematic")
                    return luaL_error(L, "unknown rigid body motion");
                if (std::memchr(text, 0, size))
                    return luaL_error(L, "%s.%s contains a NUL character", c.type.c_str(), f.name.c_str());
                break;
            default:
                if (lua_isnil(L, 4))
                    break;
                if (f.type == ScriptFieldType::Node && luaL_testudata(L, 4, objectType))
                    target = ObjectID(L, 4);
                if (f.type == ScriptFieldType::Light && luaL_testudata(L, 4, lightType))
                {
                    auto light = Light(L, 4);
                    if (ResolveLight(host, light))
                        target = light.id;
                }
                if (auto* a = static_cast<AssetRef*>(luaL_testudata(L, 4, assetType)))
                    if (a->type == f.type && a->ref.generation == host.context->generation &&
                        AssetIndex(host.context->scene, a->type, a->ref.id, a->index))
                        target = a->ref.id;
                if (!target)
                    return luaL_error(L, "%s.%s expects a live %s in this document", c.type.c_str(), f.name.c_str(),
                                      scriptFieldTypes[size_t(f.type)]);
            }
            if (c.type == "Animator" && f.type == ScriptFieldType::Clip && target)
            {
                auto& scene = host.context->scene;
                auto source = std::ranges::find(scene.clips, target, &Clip::documentID);
                int index = scene.AnimatorClip(c.owner, int(source - scene.clips.begin()));
                if (index < 0)
                    return luaL_error(L, "No playable clip binding for this Animator hierarchy");
                target = scene.clips[index].documentID;
            }
            if (c.type == "Armature")
            {
                // Stage the checked mapping with the field so a failed callback cannot rebind a mesh.
                {
                    auto binding = c;
                    String error;
                    if (host.context->scene.BindArmature(binding, target, error))
                    {
                        host.edits.back().fields.push_back(
                            {c.documentID, std::move(binding.fields.front()), std::move(binding.bones)});
                        return 0;
                    }
                    lua_pushstring(L, error.c_str());
                }
                return lua_error(L);
            }
            ScriptField value{.name = f.name, .type = f.type, .boolean = boolean, .number = number, .target = target};
            if (text)
                value.text.assign(text, size);
            host.edits.back().fields.push_back({c.documentID, std::move(value)});
            return 0;
        }
        template <auto method>
        static int Animation(lua_State* L)
        {
            auto& host = Active(L, animationType);
            if (!host.immediate || !host.context->animation || host.transaction)
                return luaL_error(L, "animation access requires a mounted panel outside a document transaction");
            return method(L, *host.context);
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
            const char* menu = "";
            if (kind == Command && !lua_isnoneornil(L, 4))
            {
                luaL_checktype(L, 4, LUA_TTABLE);
                lua_getfield(L, 4, "add_menu");
                if (!lua_isnil(L, -1))
                    menu = Name(L, -1);
            }
            bool open = false, menuBar = false;
            PanelMount mount{};
            if (kind == ImmediatePanel && !lua_isnoneornil(L, 4))
            {
                luaL_checktype(L, 4, LUA_TTABLE);
                lua_getfield(L, 4, "open");
                open = lua_toboolean(L, -1);
                lua_getfield(L, 4, "menu_bar");
                menuBar = lua_toboolean(L, -1);
                lua_getfield(L, 4, "mount");
                if (!lua_isnil(L, -1))
                {
                    const char* slot = Name(L, -1);
                    if (!host.timeline)
                        return luaL_error(L, "only the bundled Timeline owns animation mounts");
                    if (!std::strcmp(slot, "timeline"))
                        mount = PanelMount::Timeline;
                    else if (!std::strcmp(slot, "animation_properties"))
                        mount = PanelMount::AnimationProperties;
                    else
                        return luaL_error(L, "unknown animation mount '%s'", slot);
                    for (auto& panel : host.panels)
                        if (panel.mount == mount)
                            return luaL_error(L, "duplicate animation mount '%s'", slot);
                    open = true;
                }
            }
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
            else if (kind == Panel || kind == ImmediatePanel)
            {
                auto& panel =
                    host.panels.emplace_back(ScriptPanel{{id, title, ref}, open, kind == ImmediatePanel, mount});
                panel.menuBar = menuBar;
            }
            else
                host.commands.push_back({{id, title, ref}, menu});
            return 0;
        }
        static int Print(lua_State* L)
        {
            return PrintLua(L, Host(L).ScopeName());
        }
        static int Install(lua_State* L)
        {
            lua_pushvalue(L, 1);
            lua_rawsetp(L, LUA_REGISTRYINDEX, &packageKey);
            if (auto& timeline = Host(L).timeline)
            {
                lua_pushcfunction(L, TimelineEvaluator::Install);
                lua_pushlightuserdata(L, timeline.get());
                lua_call(L, 1, 0);
            }
            lua_pushcfunction(L, Print);
            lua_setglobal(L, "print");
            static const luaL_Reg animation[] = {{"snapshot", Animation<TimelineView::Snapshot>},
                                                 {"roots", Animation<TimelineView::Roots>},
                                                 {"channels", Animation<TimelineView::Channels>},
                                                 {"select", Animation<TimelineView::Select>},
                                                 {"edit", Animation<TimelineView::Write>},
                                                 {"skeleton", Animation<TimelineView::Skeleton>},
                                                 {}},
                                  selection[] = {{"component", Component}, {"position", Position}, {}},
                                  document[] = {{"object", ObjectByID},
                                                {"edit", EditDocument},
                                                {"nodes", Nodes},
                                                {"asset", Asset},
                                                {}},
                                  light[] = {{"get", ReadLight}, {"node", LightNode}, {}},
                                  component[] = {{"get", GetField}, {}}, asset[] = {{"index", Index}, {}},
                                  tx[] = {{"set_mixer", SetMixer},
                                          {"get", Get},
                                          {"set", Set},
                                          {"create_node", CreateNode},
                                          {"add_component", AddComponent},
                                          {}},
                                  object[] = {{"id", ObjectIdentity},
                                              {"mixer", Mixer},
                                              {"child_with_tag", ChildWithTag},
                                              {"component", ObjectComponent},
                                              {}},
                                  services[] = {{"find", FindService}, {}},
                                  transport[] = {{"time", Time},       {"seek", Seek},       {"play", Play},
                                                 {"pause", Pause},     {"stop", Stop},       {"range", Range},
                                                 {"playing", Playing}, {"looping", Looping}, {}},
                                  ui[] = {{"text", Text},
                                          {"command", CommandButton},
                                          {"property", PropertyControl},
                                          {"distance_slider", DistanceControl},
                                          {}},
                                  gizmo[] = {{"polyline", Polyline}, {"ik", IKGuides}, {}};
            Type(L, animationType, animation);
            Type(L, selectionType, selection);
            Type(L, documentType, document);
            Type(L, lightType, light);
            Type(L, componentType, component);
            Type(L, assetType, asset);
            Type(L, txType, tx);
            Type(L, uiType, ui);
            Type(L, gizmoType, gizmo);
            Type(L, objectType, object);
            Type(L, servicesType, services);
            Type(L, transportType, transport);
            luaL_getsubtable(L, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
            lua_newtable(L);
            lua_pushcfunction(L, DeclareComponent);
            lua_setfield(L, -2, "component");
            lua_setfield(L, -2, "foundation");
            lua_newtable(L);
            auto registration = [&](const char* name, Registration kind)
            {
                lua_pushinteger(L, kind);
                lua_pushcclosure(L, Register, 1);
                lua_setfield(L, -2, name);
            };
            registration("command", Command);
            registration("panel", Panel);
            registration("gizmo", Gizmo);
            registration("inspector", Inspector);
            lua_setfield(L, -2, "foundation.editor");
            ImmediateUI::Install(L);
            lua_newtable(L);
            registration("panel", ImmediatePanel);
            lua_setfield(L, -2, "foundation.editor.ui");
            return 0;
        }
        static void PushContext(lua_State* L, ScriptPackage& host)
        {
            lua_createtable(L, 0, 4);
            if (host.context->animation)
            {
                Push(L, animationType, host.invocation);
                lua_setfield(L, -2, "animation");
            }
            lua_pushboolean(L, host.context->readOnly);
            lua_setfield(L, -2, "read_only");
            Push(L, servicesType, host.invocation);
            lua_setfield(L, -2, "services");
            int selected = host.context->selected;
            if (selected >= 0 && size_t(selected) < host.context->scene.nodes.size())
            {
                Push(L, objectType, ObjectRef{host.invocation, NodeID(*host.context, selected)});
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
            if (host.immediate)
                host.immediate->Push(L, *host.context);
            if (host.drawing)
                Push(L, uiType, host.invocation);
            if (host.overlay)
                Push(L, gizmoType, host.invocation);
            lua_call(L, host.drawing || host.overlay || host.immediate ? 2 : 1, 0);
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
        if (!id || generation != documentGeneration)
            return nullptr;
        index = ResolveIndex(scene.lights, id, index);
        return index < 0 ? nullptr : &scene.lights[index];
    }
    namespace
    {
        bool AreaLight(const SceneLight& light)
        {
            auto type = light.light.flags & kGSLightTypeMask;
            return type == kGSLightTypeDisk || type == kGSLightTypeRect;
        }
    }
    ScriptLightGroup::Value ScriptLightGroup::Read(SceneData& scene, uint64_t generation, int axis) const
    {
        Value result;
        for (auto& ref : targets)
        {
            auto* light = ref.Resolve(scene, generation);
            if (!light || (property == Size && !AreaLight(*light)))
                continue;
            float value = property == IntensityScale ? light->intensityScale :
                          property == Type ? float(light->light.flags & kGSLightTypeMask) : light->light.params[axis];
            if (result.available)
                result.mixed |= value != result.first;
            else
                result = {value, true, false};
        }
        return result;
    }
    bool ScriptLightGroup::Set(SceneData& scene, uint64_t generation, float value, int axis) const
    {
        if (!std::isfinite(value) || value < 0 ||
            (property == Size && (value <= 0 || axis < 0 || axis > 1)) ||
            (property == Type && (value < kGSLightTypeDirectional || value > kGSLightTypeRect || value != std::floor(value))))
            return false;
        bool changed = false;
        for (auto& ref : targets)
        {
            auto* light = ref.Resolve(scene, generation);
            if (!light)
                continue;
            if (property == Type)
            {
                if ((light->light.flags & kGSLightTypeMask) == uint32_t(value))
                    continue;
                light->SetType(uint32_t(value));
            }
            else
            {
                if (property == Size && !AreaLight(*light))
                    continue;
                auto& dest = property == Size ? light->light.params[axis] : light->intensityScale;
                if (dest == value)
                    continue;
                dest = value;
            }
            changed = true;
        }
        return changed;
    }
    float ScriptPackage::ReadPower(uint64_t id, float power) const
    {
        for (auto edit = edits.rbegin(); edit != edits.rend(); ++edit)
            for (auto& write : edit->writes)
                if (write.light.id == id)
                    return write.power;
        return power;
    }
    bool ScriptPackage::Load(std::unique_ptr<ScriptPackage>& active, const char* path, std::string& error,
                             bool timeline)
    {
        auto next = std::make_unique<ScriptPackage>();
        if (timeline)
        {
            next->timeline = std::make_unique<TimelineEvaluator>();
            next->timeline->Discover(std::filesystem::u8path(path).parent_path().parent_path());
        }
        if (!next->vm.Open(path, Bindings::Install, next.get(), error))
            return false;
        if (timeline && !next->timeline->Registered())
        {
            error = "Timeline package did not register a sequence evaluator";
            return false;
        }
        if (timeline)
            for (auto mount : {PanelMount::Timeline, PanelMount::AnimationProperties})
                if (std::ranges::find(next->panels, mount, &ScriptPanel::mount) == next->panels.end())
                {
                    error = "Timeline package must register both Timeline and Animation properties panels";
                    return false;
                }
        next->registering = false;
        next->RestorePanels(active.get());
        active = std::move(next);
        return true;
    }
    void ScriptPackage::RestorePanels(const ScriptPackage* previous)
    {
        if (!previous || previous->Entry() != Entry())
            return;
        for (auto& panel : panels)
            for (auto& old : previous->panels)
                if (old.id == panel.id)
                    panel.open = old.open;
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
        this->history = &history;
        bool ok = Call(dispatch, name, staged, error);
        this->history = nullptr;
        if (!ok)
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
                    ctx.scene.lights.back().documentID = item.lightID;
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
            for (auto& component : edit.added)
                ctx.scene.components.push_back(std::move(component));
            for (auto& write : edit.fields)
            {
                auto* c = ByID(ctx.scene.components, write.component);
                auto f = std::ranges::find(c->fields, write.field.name, &ScriptField::name);
                *f = std::move(write.field);
                if (c->type == "AudioPlayer" && f->name == "clip")
                {
                    c->audioName.clear();
                    c->audioBytes.clear();
                }
                if (c->type == "Armature")
                    c->bones = std::move(write.bones);
            }
            for (auto& write : edit.mixers)
                ByID(ctx.scene.components, write.component)->mixer = std::move(write.settings);
            if (!edit.added.empty() || !edit.fields.empty() || !edit.mixers.empty())
                fields |= Fields(Section::Components);
            if (fields)
                history.Commit(ctx.scene, edit.label.c_str(), fields);
        }
        edits.clear();
        ctx.transport = staged.transport;
        ctx.animation = staged.animation;
        return true;
    }
    bool ScriptPackage::DrawImmediate(size_t index, ScriptContext& ctx, DocumentHistory& history, std::string& error,
                                      int* createdRoot)
    {
        auto& panel = panels.at(index);
        CHECK(panel.immediate);
        immediate = &panel.ui;
        lua_rawgeti(vm.State(), LUA_REGISTRYINDEX, panel.callback);
        bool ok = RunChunk(Bindings::Dispatch, panel.id.c_str(), ctx, history, error, createdRoot);
        immediate->Finish(ok);
        immediate = nullptr;
        return ok;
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
    bool ScriptPackage::BuildGizmos(ScriptContext ctx, std::vector<GizmoLine>& lines, std::string& error, bool append)
    {
        if (!append)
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

    bool ScriptPackage::EvaluateTimeline(SceneData& scene, float time, int soloClip, std::string& error,
                                         TimelinePlayers* players, double dt)
    {
        if (!timeline || timelineFaulted)
            return false;
        timelineFaulted = !timeline->Evaluate(vm, scene, time, soloClip, error, players, dt);
        return !timelineFaulted;
    }

    ScriptPackage* ScriptHost::Find(PackageID id) const
    {
        auto it = packages.find(id);
        return it == packages.end() ? nullptr : it->second.get();
    }

    bool ScriptHost::Load(PackageID id, const char* entry, std::string& error)
    {
        // Opening an installed entry explicitly reloads that package in place.
        if (id == PackageID::Project)
            for (auto& [other, package] : packages)
            {
                std::error_code ec;
                if (std::filesystem::equivalent(std::filesystem::u8path(entry),
                                                std::filesystem::u8path(package->Entry()), ec))
                {
                    id = other;
                    break;
                }
            }
        std::unique_ptr<ScriptPackage> next;
        if (!ScriptPackage::Load(next, entry, error, id == PackageID::Timeline))
            return false;
        // Component types persist outside the VM and must have one unambiguous owner.
        for (auto& [other, package] : packages)
            if (other != id)
                for (auto& schema : next->Schemas())
                    if (std::ranges::find(package->Schemas(), schema.type, &ScriptComponent::type) !=
                        package->Schemas().end())
                    {
                        error = "Component type '" + std::string(schema.type.c_str()) + "' already belongs to " +
                            package->Entry();
                        return false;
                    }
        next->RestorePanels(Find(id));
        packages[id] = std::move(next);
        return true;
    }

    bool ScriptHost::Evaluate(SceneData& scene, float time, int soloClip, TimelinePlayers* players, double dt)
    {
        if (!scene.clips.empty() || !scene.tracks.empty())
        {
            auto* package = Find(PackageID::Timeline);
            std::string error;
            if (package && package->EvaluateTimeline(scene, time, soloClip, error, players, dt))
            {
                scene.SolveIK();
                return true;
            }
            if (!error.empty())
                LOG(Editor, LogError, "Timeline preview stopped: {}", error);
        }
        // Keep authored transforms editable even when the Lua scheduler is unavailable.
        scene.SamplePose({});
        scene.PropagateTransforms();
        scene.SolveIK();
        return scene.clips.empty() && scene.tracks.empty();
    }
} // namespace Editor
