#include "TimelineEvaluator.hpp"
#include <cmath>

namespace Editor
{
    int TimelineEvaluator::Install(lua_State* L)
    {
        luaL_getsubtable(L, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
        static const luaL_Reg functions[] = {{"register",
                                              [](lua_State* L)
                                              {
                                                  auto& self = *static_cast<TimelineEvaluator*>(
                                                      lua_touserdata(L, lua_upvalueindex(1)));
                                                  if (self.Registered())
                                                      return luaL_error(L, "Timeline evaluator already registered");
                                                  luaL_checktype(L, 1, LUA_TFUNCTION);
                                                  lua_pushvalue(L, 1);
                                                  self.callback = luaL_ref(L, LUA_REGISTRYINDEX);
                                                  return 0;
                                              }},
                                             {"next_strip", NextStrip},
                                             {"sample", Submit},
                                             {"float32",
                                              [](lua_State* L)
                                              {
                                                  lua_pushnumber(L, float(luaL_checknumber(L, 1)));
                                                  return 1;
                                              }},
                                             {}};
        lua_newtable(L);
        lua_pushvalue(L, 1);
        luaL_setfuncs(L, functions, 1);
        lua_setfield(L, -2, "foundation.timeline");
        lua_pop(L, 1);
        return 0;
    }

    TimelineEvaluator& TimelineEvaluator::Active(lua_State* L)
    {
        auto& self = *static_cast<TimelineEvaluator*>(lua_touserdata(L, lua_upvalueindex(1)));
        if (!self.source)
            luaL_error(L, "Timeline samples require an active evaluation");
        return self;
    }

    int TimelineEvaluator::NextStrip(lua_State* L)
    {
        auto& self = Active(L);
        const auto& tracks = self.source->tracks;
        while (self.track < tracks.size())
        {
            const auto& track = tracks[self.track];
            if (self.strip == track.strips.size())
            {
                ++self.track;
                self.strip = 0;
                continue;
            }
            const auto& s = track.strips[self.strip++];
            lua_pushinteger(L, s.clip + 1);
            lua_pushboolean(L, track.mute);
            lua_pushnumber(L, s.start);
            lua_pushnumber(L, s.end);
            lua_pushnumber(L, s.clipStart);
            lua_pushnumber(L, s.clipEnd);
            lua_pushnumber(L, s.rate);
            lua_pushnumber(L, s.influence);
            lua_pushboolean(L, s.cyclic);
            return 9;
        }
        return 0;
    }

    int TimelineEvaluator::Submit(lua_State* L)
    {
        auto& self = Active(L);
        auto clip = luaL_checkinteger(L, 1);
        float time = float(luaL_checknumber(L, 2)), influence = float(luaL_checknumber(L, 3));
        luaL_argcheck(L, clip > 0 && size_t(clip) <= self.source->clips.size(), 1, "invalid clip");
        luaL_argcheck(L, std::isfinite(time), 2, "expected finite time");
        luaL_argcheck(L, std::isfinite(influence) && influence >= 0, 3, "invalid influence");
        self.samples.push_back({int(clip - 1), time, influence});
        return 0;
    }

    bool TimelineEvaluator::Evaluate(Foundation::Scripting::Package& vm, SceneData& scene, float time, int soloClip,
                                     std::string& error)
    {
        samples.clear();
        track = strip = 0;
        auto* L = vm.State();
        lua_rawgeti(L, LUA_REGISTRYINDEX, callback);
        lua_pushnumber(L, time);
        if (soloClip < 0)
            lua_pushnil(L);
        else
            lua_pushinteger(L, soloClip + 1);
        source = &scene;
        bool ok = vm.Call(2, error);
        source = nullptr;
        if (!ok)
            return false;
        scene.SamplePose(samples);
        scene.PropagateTransforms();
        return true;
    }
} // namespace Editor
