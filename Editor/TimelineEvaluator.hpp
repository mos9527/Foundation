#pragma once
#include <Scripting/Package.hpp>
#include <map>
#include "Scene.hpp"

namespace Editor
{
    struct PlayerClock
    {
        double time{};
        bool playing{}, contributing{}, loop{};
        float duration{};
        uint64_t sequence{};
        float initialOffset{};
        bool initialLoop{};
        struct StripRef
        {
            size_t track, strip;
            int clip;
        };
        std::vector<StripRef> strips;
    };

    // Each preview or game world owns its own clocks. A Lua VM serves all players in that world.
    struct TimelinePlayers
    {
        std::map<uint64_t, PlayerClock> clocks;
        std::vector<size_t> order;
        // Rebuild the local strip and clip indices after an authored edit, never on a gameplay tick.
        void Sync(SceneData const& scene, bool preview);
        PlayerClock* Find(uint64_t id)
        {
            auto it = clocks.find(id);
            return it == clocks.end() ? nullptr : &it->second;
        }
    };

    // Owned by one VM. Strip iteration and submitted samples live only for one callback.
    class TimelineEvaluator
    {
    public:
        static int Install(lua_State* L);
        bool Registered() const { return callback != LUA_NOREF; }
        bool Evaluate(Foundation::Scripting::Package& vm, SceneData& scene, float time, int soloClip,
                      std::string& error, TimelinePlayers* players = nullptr, double dt = 0);

    private:
        static TimelineEvaluator& Active(lua_State* L);
        static int NextStrip(lua_State* L);
        static int Submit(lua_State* L);
        int callback{LUA_NOREF};
        const SceneData* source{};
        PlayerClock const* schedule{};
        size_t track{}, strip{};
        std::vector<ClipSample> samples;
    };
} // namespace Editor
