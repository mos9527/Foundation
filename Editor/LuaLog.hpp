#pragma once
#include <Core/Container.hpp>
#include <Core/Logging.hpp>
#include <lua.hpp>

namespace Editor
{
    inline int PrintLua(lua_State* L, Foundation::Core::StringView scope)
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
        LOG(Editor, LogInfo, "[Lua {}] {}", scope, Foundation::Core::StringView(message, length));
        return 0;
    }
}
