#pragma once
#include <cstdint>
#include <lua.hpp>

namespace Editor
{
    struct ScriptContext;

    // One stable owner per registered panel. Lua can retain a handle, never a live draw list.
    struct ImmediateUI
    {
        static void Install(lua_State* L);
        void Push(lua_State* L, const ScriptContext& context);
        void Finish(bool success);
        void Cancel();
        bool HasKeyboardFocus() const;

        const ScriptContext* context{};
        uint64_t serial{}, epoch{}, canvas{}, generation{};
        unsigned activeID{}, focusedID{};
        int button{};
        float scale{}, x{}, y{}, width{}, height{};
        bool row{}, sameLine{}, cancelled{};
    };
} // namespace Editor
