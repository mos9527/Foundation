#pragma once
#include <Core/Logging.hpp>
#include <lua.hpp>
#include <string_view>

namespace Editor
{
    inline int PrintLua(lua_State* L, std::string_view scope)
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
        LOG(Editor, LogInfo, "[Lua {}] {}", scope, std::string_view(message, length));
        return 0;
    }
}
