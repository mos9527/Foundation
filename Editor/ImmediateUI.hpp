#pragma once
#include <Core/Container.hpp>
#include <cstdint>
#include <lua.hpp>

namespace Editor
{
    struct ScriptContext;
    struct GameGizmoFrame;

    // A viewport readback can arrive after the control has closed or another field has armed.
    // Only stable scene IDs cross frames. Never retain a Lua handle or a panel pointer.
    struct ObjectPicker
    {
        uint64_t serial{}, ticket{}, document{}, owner{}, original{}, result{};
        unsigned field{};
        int frame{-1}, cancelFrame{-1};
        bool restricted{}, rejected{};
        Foundation::Core::HashSet<uint64_t> candidates{GLOBAL_ALLOC};
        char search[128]{};

        uint64_t Draw(const ScriptContext& ctx, const char* label, uint64_t current, const char* none, float width = 0,
                      const Foundation::Core::HashSet<uint64_t>* choices = nullptr);

        bool Active() const { return ticket && !result; }
        bool Allows(uint64_t id) const { return id && (!restricted || candidates.contains(id)); }
        void Cancel()
        {
            ticket = result = 0;
            rejected = false;
            candidates.clear();
        }
        void Submit(uint64_t request, uint64_t generation, uint64_t id)
        {
            if (!Active() || ticket != request || document != generation)
                return;
            rejected = !Allows(id);
            if (!rejected)
                result = id;
        }
    };

    // One stable owner per registered panel. Lua can retain a handle, never a live draw list.
    struct ImmediateUI
    {
        static void Install(lua_State* L);
        static void InstallGameGizmos(lua_State* L);
        void PushGameGizmos(lua_State* L);
        GameGizmoFrame* gameFrame{};
        void Push(lua_State* L, const ScriptContext& context);
        void Finish(bool success);
        void Cancel();
        bool HasKeyboardFocus() const;

        const ScriptContext* context{};
        uint64_t serial{}, epoch{}, canvas{}, generation{};
        unsigned activeID{}, focusedID{};
        Foundation::Core::HashSet<uint64_t> choices{GLOBAL_ALLOC};
        uint64_t pickerTicket{};
        int button{};
        float scale{}, x{}, y{}, width{}, height{};
        bool row{}, sameLine{}, cancelled{};
    };
} // namespace Editor
