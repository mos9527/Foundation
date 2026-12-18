#pragma once
#include <Scripting/Package.hpp>
#include <filesystem>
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
        Vector<StripRef> strips{GLOBAL_ALLOC};
        struct CustomRef
        {
            size_t track, light;
        };
        Vector<CustomRef> custom{GLOBAL_ALLOC};
        Vector<TrackData::Marker> markers{GLOBAL_ALLOC};
        Vector<size_t> events{GLOBAL_ALLOC};
        size_t cursor{}, consumed{};
        bool gameplay{};
        void Seek(double seconds);
        bool Cross(double end);
    };

    // Each preview or game world owns its own clocks. A Lua VM serves all players in that world.
    struct TimelinePlayers
    {
        Map<uint64_t, PlayerClock> clocks{GLOBAL_ALLOC};
        Vector<size_t> order{GLOBAL_ALLOC};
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
        void Discover(const std::filesystem::path& root);
        static int Install(lua_State* L);
        bool Registered() const { return callback != LUA_NOREF; }
        bool Evaluate(Foundation::Scripting::Package& vm, SceneData& scene, float time, int soloClip,
                      String& error, TimelinePlayers* players = nullptr, double dt = 0,
                      Span<const ClipSample> gameplay = {});

    private:
        static TimelineEvaluator& Active(lua_State* L);
        static int NextStrip(lua_State* L);
        static int Submit(lua_State* L);
        static int NextTrack(lua_State* L);
        static int Power(lua_State* L);
        static int Cross(lua_State* L);
        Map<String, String> extensions{GLOBAL_ALLOC};
        Vector<Pair<size_t, float>> powers{GLOBAL_ALLOC};
        int callback{LUA_NOREF};
        const SceneData* source{};
        PlayerClock* schedule{};
        size_t track{}, strip{};
        Vector<ClipSample> samples{GLOBAL_ALLOC};
    };
} // namespace Editor
