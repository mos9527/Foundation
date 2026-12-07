#pragma once
#include <Scripting/Package.hpp>
#include "Scene.hpp"

namespace Editor
{
    // Owned by one VM. Strip iteration and submitted samples live only for one callback.
    class TimelineEvaluator
    {
    public:
        static int Install(lua_State* L);
        bool Registered() const { return callback != LUA_NOREF; }
        bool Evaluate(Foundation::Scripting::Package& vm, SceneData& scene, float time, int soloClip,
                      std::string& error);

    private:
        static TimelineEvaluator& Active(lua_State* L);
        static int NextStrip(lua_State* L);
        static int Submit(lua_State* L);
        int callback{LUA_NOREF};
        const SceneData* source{};
        size_t track{}, strip{};
        std::vector<ClipSample> samples;
    };
} // namespace Editor
