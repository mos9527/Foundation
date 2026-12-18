#include <Core/MemoryMapped.hpp>
#include "TimelineEvaluator.hpp"
#include <cmath>
#include <fstream>

namespace Editor
{
    void PlayerClock::Seek(double seconds)
    {
        time = seconds;
        cursor = std::ranges::upper_bound(markers, time, {}, &TrackData::Marker::time) - markers.begin();
        events.clear();
        consumed = 0;
    }

    bool PlayerClock::Cross(double end)
    {
        if (!gameplay || markers.empty() || duration <= 0 || end <= time)
            return true;
        // (previous, current] includes the last frame, then frame zero on each wrap.
        for (;;)
        {
            while (cursor < markers.size() && markers[cursor].time <= end)
            {
                if (events.size() == 65536)
                    return false;
                events.push_back(cursor++);
            }
            if (!loop || end < duration)
                return true;
            cursor = 0;
            end -= duration;
        }
    }

    void TimelinePlayers::Sync(SceneData const& scene, bool preview)
    {
        order.clear();
        Map<uint64_t, Vector<size_t>> tracks(GLOBAL_ALLOC);
        for (size_t i = 0; i < scene.tracks.size(); ++i)
            tracks.try_emplace(scene.tracks[i].sequence, GLOBAL_ALLOC).first->second.push_back(i);
        Set<uint64_t> live(GLOBAL_ALLOC);
        for (size_t i = 0; i < scene.components.size(); ++i)
        {
            auto const& c = scene.components[i];
            if (c.type != "Timeline")
                continue;
            live.insert(c.documentID);
            order.push_back(i);
            auto& state = clocks[c.documentID];
            auto const& p = c.timeline;
            state.duration = 0;
            state.strips.clear();
            state.custom.clear();
            state.markers.clear();
            state.gameplay = !preview;
            if (auto found = tracks.find(p.sequence); found != tracks.end())
                for (auto index : found->second)
                {
                    auto const& row = scene.tracks[index];
                    state.duration = std::max(state.duration, row.Duration());
                    if (row.mute)
                        continue;
                    if (row.data.type == "markers")
                        state.markers.insert(state.markers.end(), row.data.markers.begin(), row.data.markers.end());
                    else if (!row.data.type.empty())
                    {
                        auto id = row.data.Target(c.documentID);
                        auto light = std::ranges::find(scene.lights, id, &SceneLight::documentID);
                        if (id && light != scene.lights.end())
                            state.custom.push_back({index, size_t(light - scene.lights.begin())});
                    }
                    for (size_t j = 0; j < row.strips.size(); ++j)
                    {
                        auto const& s = row.strips[j];
                        int clip = scene.BoundClip(c, s.clip);
                        if (clip >= 0 && scene.clips[clip].issue.empty())
                            state.strips.push_back({index, j, clip});
                    }
                }
            if (state.sequence != p.sequence)
            {
                state.sequence = p.sequence;
                state.playing = !preview && p.autoplay;
                state.contributing = preview || p.autoplay;
                state.time = p.offset;
                state.loop = p.loop;
            }
            if (state.initialOffset != p.offset)
                state.time = p.offset;
            if (state.initialLoop != p.loop)
                state.loop = p.loop;
            state.initialOffset = p.offset;
            state.initialLoop = p.loop;
            std::stable_sort(state.markers.begin(), state.markers.end(),
                             [](auto& a, auto& b) { return a.time < b.time; });
            state.Seek(std::clamp(state.time, 0., double(state.duration)));
        }
        std::erase_if(clocks, [&](auto const& item) { return !live.contains(item.first); });
        std::ranges::sort(order,
                          [&](size_t i, size_t j)
                          {
                              auto& a = scene.components[i];
                              auto& b = scene.components[j];
                              return std::tie(a.timeline.priority, a.documentID) <
                                  std::tie(b.timeline.priority, b.documentID);
                          });
    }

    // Only installed sibling packages can supply a track entry. Lua require remains package-local.
    void TimelineEvaluator::Discover(const std::filesystem::path& root)
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        auto base = fs::canonical(root, ec);
        if (ec)
            return;
        for (fs::directory_iterator it(base, ec), last; !ec && it != last; it.increment(ec))
        {
            auto entry = it->path() / "track.lua";
            std::error_code status;
            if (!fs::is_regular_file(entry, status) || fs::canonical(entry, status) != entry || status)
                continue;
            auto file = AssetBytes::Open(entry.generic_u8string());
            auto name = entry.generic_u8string();
            if (file)
                extensions.emplace(String(reinterpret_cast<char const*>(name.data()), name.size()),
                                   String(reinterpret_cast<char const*>(file.data()), file.size()));
        }
    }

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
                                             {"next_track", NextTrack},
                                             {"light_power", Power},
                                             {"cross", Cross},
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
        lua_newtable(L);
        int index = 0;
        for (auto& [path, code] : static_cast<TimelineEvaluator*>(lua_touserdata(L, 1))->extensions)
        {
            if (luaL_loadbufferx(L, code.data(), code.size(), path.c_str(), "t") != LUA_OK)
                return lua_error(L);
            lua_rawseti(L, -2, ++index);
        }
        lua_setfield(L, -2, "packages");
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
        int clip;
        size_t index, child;
        if (self.schedule)
        {
            if (self.strip >= self.schedule->strips.size())
                return 0;
            auto const& ref = self.schedule->strips[self.strip++];
            index = ref.track;
            child = ref.strip;
            clip = ref.clip;
            if (index >= tracks.size() || child >= tracks[index].strips.size())
                return luaL_error(L, "Stale Timeline schedule");
        }
        else
        {
            while (self.track < tracks.size() && self.strip == tracks[self.track].strips.size())
            {
                ++self.track;
                self.strip = 0;
            }
            if (self.track == tracks.size())
                return 0;
            index = self.track;
            child = self.strip++;
            clip = tracks[index].strips[child].clip;
        }
        auto const& s = tracks[index].strips[child];
        lua_pushinteger(L, clip + 1);
        lua_pushboolean(L, tracks[index].mute);
        lua_pushnumber(L, s.start);
        lua_pushnumber(L, s.end);
        lua_pushnumber(L, s.clipStart);
        lua_pushnumber(L, s.clipEnd);
        lua_pushnumber(L, s.rate);
        lua_pushnumber(L, s.influence);
        lua_pushboolean(L, s.cyclic);
        return 9;
    }

    int TimelineEvaluator::Cross(lua_State* L)
    {
        auto& self = Active(L);
        double end = luaL_checknumber(L, 1);
        if (!std::isfinite(end) || !self.schedule || !self.schedule->Cross(end))
            return luaL_error(L, "Invalid or excessive Timeline marker crossings");
        return 0;
    }

    int TimelineEvaluator::NextTrack(lua_State* L)
    {
        auto& self = Active(L);
        if (!self.schedule || self.track >= self.schedule->custom.size())
            return 0;
        auto ref = self.schedule->custom[self.track++];
        if (ref.track >= self.source->tracks.size() || ref.light >= self.source->lights.size())
            return luaL_error(L, "Stale track binding");
        auto& data = self.source->tracks[ref.track].data;
        lua_pushstring(L, data.type.c_str());
        lua_pushnumber(L, data.start);
        lua_pushnumber(L, data.end);
        lua_newtable(L);
        for (auto& p : data.parameters)
        {
            lua_pushnumber(L, p.value);
            lua_setfield(L, -2, p.name.c_str());
        }
        return 4;
    }

    int TimelineEvaluator::Power(lua_State* L)
    {
        auto& self = Active(L);
        float value = float(luaL_checknumber(L, 1));
        luaL_argcheck(L, std::isfinite(value) && value >= 0, 1, "invalid light power");
        if (!self.schedule || !self.track || self.track > self.schedule->custom.size())
            return luaL_error(L, "No active target");
        self.powers.emplace_back(self.schedule->custom[self.track - 1].light, value);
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
                                     String& error, TimelinePlayers* players, double dt,
                                     Span<const ClipSample> gameplay)
    {
        samples.clear();
        powers.clear();
        auto* L = vm.State();
        auto collect = [&](ScriptComponent const* component, PlayerClock* clock)
        {
            track = strip = 0;
            lua_rawgeti(L, LUA_REGISTRYINDEX, callback);
            lua_pushnumber(L, clock ? clock->time : time);
            if (soloClip < 0)
                lua_pushnil(L);
            else
                lua_pushinteger(L, soloClip + 1);
            if (clock)
            {
                lua_pushnumber(L, dt);
                lua_pushnumber(L, component->timeline.speed);
                lua_pushboolean(L, clock->loop);
                lua_pushnumber(L, clock->duration);
                lua_pushboolean(L, clock->playing);
            }
            source = &scene;
            schedule = clock;
            bool ok = vm.Call(clock ? 7 : 2, error, clock ? 2 : 0);
            schedule = nullptr;
            source = nullptr;
            if (!ok)
                return false;
            if (clock)
            {
                double next = lua_tonumber(L, -2);
                bool valid = lua_isnumber(L, -2) && std::isfinite(next) && next >= 0 && next <= clock->duration &&
                    lua_isboolean(L, -1);
                bool running = lua_toboolean(L, -1);
                lua_pop(L, 2);
                if (!valid)
                {
                    error = "Invalid Timeline player transport";
                    return false;
                }
                clock->time = next;
                clock->playing = running;
            }
            return true;
        };
        if (players && soloClip < 0)
        {
            for (auto index : players->order)
            {
                if (index >= scene.components.size())
                {
                    error = "Stale Timeline component";
                    return false;
                }
                auto const& c = scene.components[index];
                auto* clock = players->Find(c.documentID);
                if (!clock || c.type != "Timeline")
                {
                    error = "Expired Timeline player";
                    return false;
                }
                clock->events.clear();
                clock->consumed = 0;
                if (clock->contributing && !collect(&c, clock))
                    return false;
            }
        }
        else if (!collect(nullptr, nullptr))
            return false;
        scene.SamplePose(samples, gameplay);
        for (auto [index, value] : powers)
            scene.lights[index].sampledPower = value;
        scene.PropagateTransforms();
        return true;
    }
} // namespace Editor
