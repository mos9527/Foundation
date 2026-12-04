#include "Package.hpp"
#include <algorithm>
#include <fstream>
#include <iterator>

namespace Foundation::Scripting
{
    namespace fs = std::filesystem;
    namespace
    {
        std::string UTF8(const fs::path& path)
        {
            auto bytes = path.generic_u8string();
            return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
        }
        int Traceback(lua_State* L)
        {
            const char* message = lua_tostring(L, 1);
            luaL_traceback(L, L, message ? message : "Lua raised a non-string error", 1);
            return 1;
        }
    } // namespace

    Package::~Package()
    {
        if (state)
            lua_close(state);
    }

    bool Package::Call(int arguments, std::string& error, int results)
    {
        int base = lua_gettop(state) - arguments;
        lua_pushcfunction(state, Traceback);
        lua_insert(state, base);
        bool ok = lua_pcall(state, arguments, results, base) == LUA_OK;
        if (!ok)
        {
            const char* message = lua_tostring(state, -1);
            error = message ? message : "Lua call failed";
        }
        if (ok)
            lua_remove(state, base);
        else
            lua_settop(state, base - 1);
        return ok;
    }

    bool Package::Read(const fs::path& path)
    {
        std::ifstream stream(path, std::ios::binary);
        chunkName = "@" + UTF8(path);
        if (stream)
        {
            source.assign(std::istreambuf_iterator<char>(stream), {});
            if (!stream.bad())
                return true;
        }
        readError = "Could not read " + UTF8(path);
        return false;
    }

    bool Package::ReadModule(std::string_view name)
    {
        // Dot-separated identifiers resolve under the entry file's directory on every platform.
        bool afterDot = true;
        for (char c : name)
        {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (c >= '0' && c <= '9' && !afterDot))
                afterDot = false;
            else if (c == '.' && !afterDot)
                afterDot = true;
            else
            {
                readError = "Invalid package module name";
                return false;
            }
        }
        if (afterDot)
        {
            readError = "Empty package module name";
            return false;
        }
        std::string relative(name);
        std::replace(relative.begin(), relative.end(), '.', '/');
        std::error_code ec;
        auto file = fs::canonical(root / (relative + ".lua"), ec);
        auto within = file.lexically_relative(root);
        if (ec || within.empty() || *within.begin() == ".." || !fs::is_regular_file(file, ec))
        {
            readError = "No package module '" + std::string(name) + "' in " + UTF8(root);
            return false;
        }
        return Read(file);
    }

    int Package::Search(lua_State* L)
    {
        auto* self = static_cast<Package*>(lua_touserdata(L, lua_upvalueindex(1)));
        size_t size;
        const char* name = luaL_checklstring(L, 1, &size);
        if (!self->ReadModule({name, size}))
        {
            lua_pushstring(L, self->readError.c_str());
            return 1;
        }
        if (luaL_loadbufferx(L, self->source.data(), self->source.size(), self->chunkName.c_str(), "t") != LUA_OK)
            return lua_error(L);
        return 1;
    }

    int Package::Initialize(lua_State* L)
    {
        luaL_openselectedlibs(L, LUA_GLIBK | LUA_LOADLIBK | LUA_TABLIBK | LUA_STRLIBK | LUA_MATHLIBK | LUA_UTF8LIBK, 0);
        for (auto key : {"dofile", "loadfile", "load"})
        {
            lua_pushnil(L);
            lua_setglobal(L, key);
        }
        lua_getglobal(L, "package");
        lua_getfield(L, -1, "searchers");
        if (static_cast<Package*>(lua_touserdata(L, 1))->root.empty())
            lua_pushnil(L);
        else
        {
            lua_pushvalue(L, 1);
            lua_pushcclosure(L, Search, 1);
        }
        lua_rawseti(L, -2, 2);
        for (int i : {3, 4})
        {
            lua_pushnil(L);
            lua_rawseti(L, -2, i);
        }
        lua_pop(L, 1);
        for (auto key : {"loadlib", "searchpath", "path", "cpath"})
        {
            lua_pushnil(L);
            lua_setfield(L, -2, key);
        }
        return 0;
    }

    bool Package::Open(const char* entry, lua_CFunction install, void* host, std::string& error)
    {
        if (state)
        {
            error = "Package is already open";
            return false;
        }
        fs::path path;
        if (entry)
        {
            std::error_code ec;
            path = fs::canonical(fs::u8path(entry), ec);
            if (ec || !fs::is_regular_file(path, ec))
            {
                error = std::string("Could not open Lua package entry ") + entry;
                return false;
            }
            root = path.parent_path();
            entryName = UTF8(path);
            name =
                UTF8(path.filename() == "editor.lua" && !root.filename().empty() ? root.filename() : path.filename());
        }
        state = luaL_newstate();
        if (!state)
        {
            error = "Could not allocate Lua VM";
            return false;
        }
        lua_pushcfunction(state, Initialize);
        lua_pushlightuserdata(state, this);
        if (!Call(1, error))
            return false;
        if (install)
        {
            lua_pushcfunction(state, install);
            lua_pushlightuserdata(state, host);
            if (!Call(1, error))
                return false;
        }
        if (!entry)
            return true;
        if (!Read(path))
        {
            error = readError;
            return false;
        }
        if (luaL_loadbufferx(state, source.data(), source.size(), chunkName.c_str(), "t") != LUA_OK)
        {
            error = lua_tostring(state, -1);
            lua_pop(state, 1);
            return false;
        }
        return Call(0, error);
    }
} // namespace Foundation::Scripting
