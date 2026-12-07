#include <map>
#include "Behaviour.hpp"
#include "PlaySession.hpp"

namespace Editor
{
    using namespace Foundation::Physics;
    bool PlaySession::StartBehaviours(ProjectLibrary* library, std::string& error)
    {
        std::unordered_map<uint64_t, std::vector<size_t>> byOwner;
        for (size_t i = 0; i < world.components.size(); ++i)
            byOwner[world.components[i].owner].push_back(i);
        std::map<std::pair<String, String>, int> prototypes;
        contactReceivers.resize(world.nodes.size());
        for (int node : world.order)
        {
            auto id = world.nodes[node].documentID;
            nodeIndices.emplace(id, node);
            auto owned = byOwner.find(id);
            if (owned == byOwner.end())
                continue;
            ScriptComponent const* collider = nullptr;
            PhysicsMotionType motion = PhysicsMotionType::Static;
            bool rigid = false;
            for (auto i : owned->second)
            {
                auto const& c = world.components[i];
                if (IsCollider(c.type))
                {
                    if (collider)
                    {
                        error = "Multiple colliders on " + std::string(world.nodes[node].name.c_str());
                        return false;
                    }
                    collider = &c;
                }
                if (c.type == "RigidBody")
                {
                    rigid = true;
                    auto f = std::ranges::find(c.fields, "motion", &ScriptField::name);
                    if (f == c.fields.end() || f->type != ScriptFieldType::String ||
                        (f->text != "dynamic" && f->text != "kinematic" && f->text != "static"))
                    {
                        error = "RigidBody motion must be dynamic, kinematic or static";
                        return false;
                    }
                    if (f->text == "dynamic")
                        motion = PhysicsMotionType::Dynamic;
                    if (f->text == "kinematic")
                        motion = PhysicsMotionType::Kinematic;
                }
                if (c.type == "LuaBehaviour" && (!c.scriptAsset.empty() || !c.scriptName.empty()))
                {
                    contactReceivers[node].push_back(instances.size());
                    instances.push_back({i, node, LUA_NOREF, LUA_NOREF});
                }
            }
            if (rigid && !collider)
            {
                error = std::string(world.nodes[node].name.c_str()) + " needs a collider for its RigidBody";
                return false;
            }
            if (!collider)
                continue;
            bool sphere = collider->type == "SphereCollider", sensor = false;
            float3 size(1);
            for (auto const& f : collider->fields)
            {
                if (f.name == "is_trigger")
                {
                    sensor = f.boolean;
                    continue;
                }
                if (f.type != ScriptFieldType::Number ||
                    !(f.number > 0 && f.number <= std::numeric_limits<float>::max() / 2))
                {
                    error = "Invalid collider size on " + std::string(world.nodes[node].name.c_str());
                    return false;
                }
                if (sphere && f.name == "radius")
                    size = float3(2 * f.number);
                else if (f.name == "width")
                    size.x = float(f.number);
                else if (f.name == "height")
                    size.y = float(f.number);
                else if (f.name == "depth")
                    size.z = float(f.number);
            }
            if (!AddBody(node, sphere, motion, sensor, size, error))
                return false;
        }
        if (instances.empty())
            return true;
        if (!gameplay.Open(nullptr, Install, this, error))
            return false;
        auto* L = gameplay.State();
        for (auto& instance : instances)
        {
            auto const& c = world.components[instance.component];
            auto key =
                c.scriptAsset.empty() ? std::pair{c.scriptName, c.scriptSource} : std::pair{c.scriptAsset, String{}};
            auto [proto, added] = prototypes.try_emplace(std::move(key));
            if (added)
            {
                String source = c.scriptSource, name = c.scriptName, why;
                if (!c.scriptAsset.empty() && (!library || !library->ReadScript(c.scriptAsset, name, source, why)))
                {
                    error = Format("{}: missing {} ({})", world.nodes[instance.node].name, c.scriptAsset, why).c_str();
                    return false;
                }
                if (!LoadPrototype(gameplay, name, source, error))
                {
                    error = std::string(world.nodes[instance.node].name.c_str()) + ": " + error;
                    return false;
                }
                proto->second = luaL_ref(L, LUA_REGISTRYINDEX);
            }
            lua_newtable(L);
            lua_pushinteger(L, c.owner);
            lua_setfield(L, -2, "node");
            for (auto const& f : c.fields)
            {
                switch (f.type)
                {
                case ScriptFieldType::Boolean:
                    lua_pushboolean(L, f.boolean);
                    break;
                case ScriptFieldType::String:
                    lua_pushlstring(L, f.text.data(), f.text.size());
                    break;
                case ScriptFieldType::Clip:
                    PushClip(L, f.target);
                    break;
                case ScriptFieldType::Number:
                    lua_pushnumber(L, f.number);
                    break;
                default:
                    if (f.target)
                        lua_pushinteger(L, f.target);
                    else
                        lua_pushnil(L);
                    break;
                }
                lua_setfield(L, -2, f.name.c_str());
            }
            instance.prototype = proto->second;
            lua_newtable(L);
            lua_rawgeti(L, LUA_REGISTRYINDEX, proto->second);
            lua_setfield(L, -2, "__index");
            lua_setmetatable(L, -2);
            instance.ref = luaL_ref(L, LUA_REGISTRYINDEX);
        }
        if (physics)
            physics->EnableContactEvents();
        startingBehaviours = true;
        for (auto const& instance : instances)
            if (!Callback(instance, "start", error))
            {
                startingBehaviours = false;
                return false;
            }
        startingBehaviours = false;
        return true;
    }

    void PlaySession::RequireUpdate(lua_State* L) const
    {
        if (gizmos.gameFrame)
            luaL_error(L, "Game gizmos are draw-only");
    }

    bool PlaySession::DrawGizmos(GameGizmoFrame& frame, float x, float y, float width, float height, std::string& error)
    {
        frame.lines.clear();
        gizmos.x = x;
        gizmos.y = y;
        gizmos.width = width;
        gizmos.height = height;
        gizmos.gameFrame = &frame;
        for (auto const& instance : instances)
        {
            bool ok = Callback(instance, "on_draw_gizmos", error);
            gizmos.canvas = 0;
            if (!ok)
            {
                gizmos.gameFrame = nullptr;
                frame.lines.clear();
                return false;
            }
        }
        gizmos.gameFrame = nullptr;
        return true;
    }

    bool PlaySession::Callback(Instance const& instance, char const* method, std::string& error, double dt,
                               PhysicsContact const* contact, int other, bool reverse)
    {
        auto* L = gameplay.State();
        lua_rawgeti(L, LUA_REGISTRYINDEX, instance.prototype);
        lua_pushstring(L, method);
        lua_rawget(L, -2);
        lua_remove(L, -2);
        if (lua_isnil(L, -1))
        {
            lua_pop(L, 1);
            return true;
        }
        lua_rawgeti(L, LUA_REGISTRYINDEX, instance.ref);
        int args = 1;
        if (gizmos.gameFrame)
        {
            gizmos.PushGameGizmos(L);
            ++args;
        }
        if (dt > 0)
        {
            lua_pushnumber(L, dt);
            ++args;
        }
        if (contact)
        {
            lua_pushinteger(L, world.nodes[other].documentID);
            if (!contact->sensor && contact->entered)
            {
                lua_newtable(L);
                lua_insert(L, -2);
                lua_setfield(L, -2, "other");
                auto vector = [&](char const* name, float3 v)
                {
                    lua_createtable(L, 3, 0);
                    for (int i = 0; i < 3; ++i)
                    {
                        lua_pushnumber(L, v[i]);
                        lua_rawseti(L, -2, i + 1);
                    }
                    lua_setfield(L, -2, name);
                };
                vector("point", contact->point);
                vector("normal", reverse ? -contact->normal : contact->normal);
            }
            ++args;
        }
        if (gameplay.Call(args, error))
            return true;
        auto const& c = world.components[instance.component];
        error =
            Format("{} / {} #{} ({}): {}", world.nodes[instance.node].name, c.scriptName, c.documentID, method, error)
                .c_str();
        return false;
    }

    bool PlaySession::DeliverContacts(std::string& error)
    {
        if (instances.empty())
            return true;
        for (auto& event : physics->TakeContacts())
        {
            int first = bodyNodes.at(event.first.index), second = bodyNodes.at(event.second.index);
            auto method = event.sensor ? (event.entered ? "on_trigger_enter" : "on_trigger_exit")
                                       : (event.entered ? "on_collision_enter" : "on_collision_exit");
            for (int receiver : {first, second})
                for (auto i : contactReceivers[receiver])
                    if (!Callback(instances[i], method, error, 0, &event, receiver == first ? second : first,
                                  receiver == second))
                        return false;
        }
        return true;
    }
} // namespace Editor
