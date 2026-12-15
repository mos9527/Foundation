#include "Behaviour.hpp"

namespace Editor
{
    ScriptComponent PhysicsComponent(StringView type)
    {
        ScriptComponent c{.type = String(type)};
        if (IsCollider(type))
        {
            c.fields.push_back({.name = "is_trigger", .type = ScriptFieldType::Boolean});
            if (type == "SphereCollider")
                c.fields.push_back({.name = "radius", .type = ScriptFieldType::Number, .number = .5});
            else
                for (auto name : {"width", "height", "depth"})
                    c.fields.push_back({.name = name, .type = ScriptFieldType::Number, .number = 1});
        }
        else if (type == "RigidBody")
            c.fields.push_back({.name = "motion", .type = ScriptFieldType::String, .text = "dynamic"});
        return c;
    }

    static bool LoadChunk(lua_State* L, String const& name, String const& source, std::string& error)
    {
        if (luaL_loadbufferx(L, source.data(), source.size(), Format("@{}", name).c_str(), "t") != LUA_OK)
        {
            error = lua_tostring(L, -1);
            lua_pop(L, 1);
            return false;
        }
        // Each asset has its own globals and shares the session's standard libraries.
        lua_newtable(L);
        lua_newtable(L);
        lua_pushglobaltable(L);
        lua_setfield(L, -2, "__index");
        lua_setmetatable(L, -2);
        lua_setupvalue(L, -2, 1);
        return true;
    }

    bool InstallModules(lua_State* L, std::span<const ScriptModule> modules, std::string& error)
    {
        // Native require handles lazy execution and caching. Never search the host filesystem.
        luaL_getsubtable(L, LUA_REGISTRYINDEX, LUA_PRELOAD_TABLE);
        for (auto const& module : modules)
        {
            auto name = module.Name();
            lua_getfield(L, -1, name.c_str());
            bool duplicate = !lua_isnil(L, -1);
            lua_pop(L, 1);
            if (name.empty() || duplicate)
            {
                error = Format("Invalid or duplicate Lua module '{}'.", module.path).c_str();
                lua_pop(L, 1);
                return false;
            }
            if (!LoadChunk(L, module.path, module.source, error))
            {
                lua_pop(L, 1);
                return false;
            }
            lua_setfield(L, -2, name.c_str());
        }
        lua_pop(L, 1);
        return true;
    }

    bool LoadPrototype(Foundation::Scripting::Package& vm, String const& name, String const& source, std::string& error)
    {
        auto* L = vm.State();
        if (!LoadChunk(L, name, source, error))
            return false;
        if (!vm.Call(0, error, 1))
            return false;
        if (lua_istable(L, -1))
            return true;
        lua_pop(L, 1);
        error = std::string(name.c_str()) + " must return a behaviour table";
        return false;
    }

    bool MakeBehaviour(ProjectLibrary& library, String const& id, ScriptComponent& component, String& error)
    {
        String source, name;
        std::vector<ScriptModule> modules;
        if (!library.ReadScript(id, name, source, error) || !library.ReadModules(modules, error))
            return false;
        if (name.starts_with("Modules/"))
        {
            error = "Project modules are loaded with require and cannot be attached as behaviours.";
            return false;
        }
        if (!DescribeBehaviour(name, source, component, error, modules))
            return false;
        component.scriptAsset = id;
        return true;
    }

    bool DescribeBehaviour(String const& name, String const& source, ScriptComponent& component, String& error,
                           std::span<const ScriptModule> modules)
    {
        Foundation::Scripting::Package vm;
        std::string diagnostic;
        auto install = [](lua_State* L)
        {
            luaL_getsubtable(L, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
            lua_newtable(L);
            lua_setfield(L, -2, "foundation");
            return 0;
        };
        if (!vm.Open(nullptr, install, nullptr, diagnostic) || !InstallModules(vm.State(), modules, diagnostic) ||
            !LoadPrototype(vm, name, source, diagnostic))
        {
            error = diagnostic.c_str();
            return false;
        }
        ScriptComponent result{.type = "LuaBehaviour", .scriptName = name};
        auto* L = vm.State();
        lua_pushliteral(L, "fields");
        lua_rawget(L, -2);
        if (!lua_isnil(L, -1))
        {
            if (!lua_istable(L, -1))
            {
                error = "Expected a table of behaviour fields.";
                return false;
            }
            lua_pushnil(L);
            while (lua_next(L, -2))
            {
                if (lua_type(L, -2) != LUA_TSTRING)
                {
                    error = "Expected a named behaviour field.";
                    return false;
                }
                size_t length{};
                auto key = lua_tolstring(L, -2, &length);
                if (std::memchr(key, 0, length))
                {
                    error = "NUL in behaviour field name.";
                    return false;
                }
                ScriptField f{.name = key};
                if (f.name.empty() || f.name == "node" || f.name == "start" || f.name == "update" ||
                    f.name == "fixed_update" || f.name == "late_update" || f.name.starts_with("on_"))
                {
                    error = Format("Reserved behaviour field '{}'.", f.name);
                    return false;
                }
                switch (lua_type(L, -1))
                {
                case LUA_TBOOLEAN:
                    f.type = ScriptFieldType::Boolean;
                    f.boolean = lua_toboolean(L, -1);
                    break;
                case LUA_TNUMBER:
                    f.type = ScriptFieldType::Number;
                    f.number = lua_tonumber(L, -1);
                    if (!std::isfinite(f.number))
                    {
                        error = "Expected a finite field default.";
                        return false;
                    }
                    break;
                case LUA_TSTRING:
                    {
                        size_t size{};
                        auto text = lua_tolstring(L, -1, &size);
                        if (std::memchr(text, 0, size))
                        {
                            error = "NUL in behaviour field default.";
                            return false;
                        }
                        f.type = ScriptFieldType::String;
                        f.text.assign(text, size);
                        break;
                    }
                case LUA_TTABLE:
                    lua_pushliteral(L, "type");
                    lua_rawget(L, -2);
                    if (lua_type(L, -1) == LUA_TSTRING && std::string_view(lua_tostring(L, -1)) == "Clip")
                        f.type = ScriptFieldType::Clip;
                    else if (lua_type(L, -1) == LUA_TSTRING && std::string_view(lua_tostring(L, -1)) == "Node")
                        f.type = ScriptFieldType::Node;
                    else
                    {
                        error = "Expected a Node or Clip reference declaration.";
                        return false;
                    }
                    lua_pop(L, 1);
                    break;
                default:
                    error = "Unsupported behaviour field default.";
                    return false;
                }
                result.fields.push_back(std::move(f));
                lua_pop(L, 1);
            }
        }
        std::ranges::sort(result.fields, {}, &ScriptField::name);
        component = std::move(result);
        return true;
    }
} // namespace Editor
