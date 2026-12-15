#include "PlaySession.hpp"
#include "LuaLog.hpp"
#include <cmath>
#include <unordered_set>

namespace Editor
{
    namespace
    {
        constexpr char playerType[] = "Foundation.Play.Timeline";
        constexpr char lightType[] = "Foundation.Play.Light";
        size_t LightIndex(lua_State* L)
        {
            return *static_cast<size_t*>(luaL_checkudata(L, 1, lightType));
        }
    }

    PlaySession& PlaySession::Host(lua_State* L)
    {
        return *static_cast<PlaySession*>(lua_touserdata(L, lua_upvalueindex(1)));
    }

    int PlaySession::Install(lua_State* L)
    {
        lua_pushcfunction(L, [](lua_State* state) { return PrintLua(state, "Play"); });
        lua_setglobal(L, "print");
        auto bind = [&](const char* name, lua_CFunction fn)
        {
            lua_pushvalue(L, 1);
            lua_pushcclosure(L, fn, 1);
            lua_setfield(L, -2, name);
        };
        luaL_newmetatable(L, playerType);
        lua_newtable(L);
        for (auto method : {"play", "pause", "stop", "seek", "time", "playing", "duration", "next_marker"})
        {
            lua_pushvalue(L, 1);
            lua_pushstring(L, method);
            lua_pushcclosure(L, ControlTimeline, 2);
            lua_setfield(L, -2, method);
        }
        lua_setfield(L, -2, "__index");
        lua_pushstring(L, playerType);
        lua_setfield(L, -2, "__metatable");
        lua_pop(L, 1);
        luaL_newmetatable(L, lightType);
        lua_newtable(L);
        bind("get", GetPower);
        bind("set", SetPower);
        lua_setfield(L, -2, "__index");
        lua_pushstring(L, lightType);
        lua_setfield(L, -2, "__metatable");
        lua_pop(L, 1);
        luaL_getsubtable(L, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
        lua_newtable(L);
        bind("bind_action", BindAction);
        bind("bind_axis", BindAxis);
        bind("axis", Axis);
        bind("pressed", Pressed);
        bind("down", Down);
        bind("pointer_delta", [](lua_State* state)
        {
            auto& host = Host(state);
            auto delta = host.inFrameUpdate ? host.framePointerDelta : host.pointerDelta;
            lua_pushnumber(state, delta.x);
            lua_pushnumber(state, delta.y);
            lua_pushnumber(state, delta.z);
            return 3;
        });
        bind("configure_view", [](lua_State* state)
        {
            auto& host = Host(state);
            if (!host.startingBehaviours)
                return luaL_error(state, "Configure the Game view in start");
            luaL_checktype(state, 1, LUA_TTABLE);
            auto option = [&](const char* name, auto& value)
            {
                lua_getfield(state, 1, name);
                if (!lua_isnil(state, -1))
                {
                    luaL_checktype(state, -1, LUA_TBOOLEAN);
                    value = bool(lua_toboolean(state, -1));
                }
                lua_pop(state, 1);
            };
            auto options = host.viewOptions;
            option("capture_mouse", options.captureMouse);
            option("auto_exposure", options.autoExposure);
            option("realtime_pt", options.realtimePT);
            host.viewOptions = options;
            return 0;
        });
        bind("light", [](lua_State* state)
        {
            auto& host = Host(state);
            auto node = host.nodeIndices.find(uint64_t(luaL_checkinteger(state, 1)));
            if (node != host.nodeIndices.end())
                for (size_t i = 0; i < host.world.lights.size(); ++i)
                    if (host.world.lights[i].node == node->second)
                    {
                        *static_cast<size_t*>(lua_newuserdatauv(state, sizeof(size_t), 0)) = i;
                        luaL_setmetatable(state, lightType);
                        return 1;
                    }
            lua_pushnil(state);
            return 1;
        });
        bind("set_status", SetStatus);
        auto& session = *static_cast<PlaySession*>(lua_touserdata(L, 1));
        // Registry references belong to the project VM. Legacy runtime packages own separate VMs.
        if (L == session.gameplay.State())
        {
            bind("get_component", [](lua_State* state) { return QueryComponents(state, ComponentQuery::FirstOnNode); });
            bind("get_components", [](lua_State* state) { return QueryComponents(state, ComponentQuery::AllOnNode); });
            bind("find_components", [](lua_State* state) { return QueryComponents(state, ComponentQuery::AllInScene); });
            bind("find_nodes", FindNodes);
        }
        bind("on_tick", OnTick);
        bind("audio", NodeAudio);
        InstallAudio(L);
        ImmediateUI::InstallGameGizmos(L);
        bind("body", NodeBody);
        bind("position", NodePosition);
        bind("set_local_pose", SetNodePose);
        bind("raycast", RayCast);
        bind("timeline", NodeTimeline);
        bind("bound_lights", BoundLights);
        InstallAnimator(L);
        InstallPhysics(L);
        lua_setfield(L, -2, "foundation");
        return 0;
    }

    int PlaySession::NodeTimeline(lua_State* L)
    {
        auto owner = uint64_t(luaL_checkinteger(L, 1));
        for (auto const& c : Host(L).world.components)
            if (c.type == "Timeline" && c.owner == owner)
            {
                *static_cast<uint64_t*>(lua_newuserdatauv(L, sizeof(uint64_t), 0)) = c.documentID;
                luaL_setmetatable(L, playerType);
                return 1;
            }
        lua_pushnil(L);
        lua_pushliteral(L, "Node has no Timeline component");
        return 2;
    }

    int PlaySession::ControlTimeline(lua_State* L)
    {
        auto& host = Host(L);
        auto id = *static_cast<uint64_t*>(luaL_checkudata(L, 1, playerType));
        auto* clock = host.players.Find(id);
        auto* player = host.world.Player(id);
        if (!clock || !player)
            return luaL_error(L, "Expired Timeline player");
        std::string_view method(lua_tostring(L, lua_upvalueindex(2)));
        if (method != "time" && method != "playing" && method != "duration")
            host.RequireUpdate(L);
        if (method == "next_marker")
        {
            if (clock->consumed == clock->events.size())
                return 0;
            auto& marker = clock->markers[clock->events[clock->consumed++]];
            lua_pushstring(L, marker.name.c_str());
            lua_pushnumber(L, marker.time);
            return 2;
        }
        if (method == "time")
        {
            lua_pushnumber(L, clock->time);
            return 1;
        }
        if (method == "playing")
        {
            lua_pushboolean(L, clock->playing);
            return 1;
        }
        if (method == "duration")
        {
            lua_pushnumber(L, clock->duration);
            return 1;
        }
        if (method == "play")
        {
            if (clock->time >= clock->duration)
                clock->Seek(0);
            clock->playing = clock->contributing = true;
        }
        else if (method == "pause")
            clock->playing = false;
        else if (method == "stop")
        {
            clock->playing = clock->contributing = false;
            clock->Seek(std::min(player->timeline.offset, clock->duration));
        }
        else
        {
            double time = luaL_checknumber(L, 2);
            luaL_argcheck(L, std::isfinite(time), 2, "expected finite time");
            clock->Seek(std::clamp(time, 0., double(clock->duration)));
            clock->playing = false;
            clock->contributing = true;
        }
        return 0;
    }

    int PlaySession::BindAction(lua_State* L) { return RegisterAction(L, false); }
    int PlaySession::BindAxis(lua_State* L) { return RegisterAction(L, true); }

    int PlaySession::RegisterAction(lua_State* L, bool axis)
    {
        auto& host = Host(L);
        auto name = luaL_checkstring(L, 1);
        auto label = luaL_optstring(L, 3, name);
        if ((!host.loadingRuntime && !host.startingBehaviours) || !*name)
            return luaL_error(L, "Register a named input at startup");
        // Validate before constructing the C++ binding. Lua errors unwind via longjmp.
        auto key = [&](int index)
        {
            if (lua_type(L, index) != LUA_TSTRING || !*lua_tostring(L, index))
                luaL_error(L, "Expected a nonempty key for '%s'", name);
            return lua_tostring(L, index);
        };
        const char *negative = "", *positive = "", *analog = "";
        size_t count = 0;
        if (axis)
        {
            luaL_checktype(L, 2, LUA_TTABLE);
            auto field = [&](const char* part)
            {
                lua_getfield(L, 2, part);
                return lua_isnil(L, -1) ? "" : key(-1);
            };
            negative = field("negative");
            positive = field("positive");
            analog = field("axis");
            if (!*negative && !*positive && !*analog)
                return luaL_error(L, "Empty axis '%s'", name);
        }
        else if (lua_istable(L, 2))
        {
            count = lua_rawlen(L, 2);
            if (!count || count > 32)
                return luaL_error(L, "Expected 1 to 32 keys for '%s'", name);
            for (size_t i = 1; i <= count; ++i)
            {
                lua_rawgeti(L, 2, i);
                key(-1);
                lua_pop(L, 1);
            }
        }
        else
            key(2);
        {
            Action action{name, {}, label};
            auto describe = [&](const char* text)
            {
                if (!*text)
                    return;
                if (!action.key.empty())
                    action.key += " / ";
                action.key += text;
            };
            if (axis)
            {
                action.negative = negative;
                action.positive = positive;
                action.axis = analog;
                describe(negative);
                describe(positive);
                describe(analog);
            }
            else if (count)
                for (size_t i = 1; i <= count; ++i)
                {
                    lua_rawgeti(L, 2, i);
                    action.buttons.emplace_back(lua_tostring(L, -1));
                    describe(lua_tostring(L, -1));
                    lua_pop(L, 1);
                }
            else
            {
                action.buttons.emplace_back(lua_tostring(L, 2));
                describe(lua_tostring(L, 2));
            }
            auto it = std::ranges::find(host.actions, name, &Action::name);
            if (it == host.actions.end())
            {
                host.actions.push_back(std::move(action));
                return 0;
            }
            if (host.startingBehaviours && it->label == label && it->buttons == action.buttons &&
                it->negative == negative && it->positive == positive && it->axis == analog)
                return 0;
        }
        return luaL_error(L, "Conflicting action '%s'", name);
    }

    void PlaySession::SetAxis(size_t index, float value)
    {
        auto& a = actions.at(index);
        a.value = std::clamp(value, -1.f, 1.f);
        bool down = std::abs(a.value) > .1f;
        if (down && !a.down)
            a.pressed = a.framePressed = true;
        a.down = down;
    }

    int PlaySession::Axis(lua_State* L)
    {
        auto name = luaL_checkstring(L, 1);
        for (auto& a : Host(L).actions)
            if (a.name == name)
            {
                lua_pushnumber(L, a.value);
                return 1;
            }
        return luaL_error(L, "Unknown axis '%s'", name);
    }

    void PlaySession::SetInput(size_t index, bool down, bool pressed)
    {
        auto& action = actions.at(index);
        action.value = down ? 1.f : 0.f;
        action.down = down;
        action.pressed |= pressed;
        action.framePressed |= pressed;
    }

    void PlaySession::ClearInput()
    {
        pointerDelta = framePointerDelta = float3(0);
        for (auto& action : actions)
        {
            action.value = 0;
            action.down = action.pressed = action.framePressed = false;
        }
    }

    int PlaySession::ReadAction(lua_State* L, bool held)
    {
        const char* name = luaL_checkstring(L, 1);
        auto& host = Host(L);
        for (auto& action : host.actions)
            if (action.name == name)
            {
                bool pressed = host.inFrameUpdate ? action.framePressed : action.pressed;
                lua_pushboolean(L, held ? action.down : pressed);
                return 1;
            }
        return luaL_error(L, "Unknown action '%s'", name);
    }

    int PlaySession::Pressed(lua_State* L)
    {
        return ReadAction(L, false);
    }

    int PlaySession::Down(lua_State* L)
    {
        return ReadAction(L, true);
    }

    int PlaySession::SetStatus(lua_State* L)
    {
        Host(L).RequireUpdate(L);
        Host(L).status = luaL_checkstring(L, 1);
        return 0;
    }

    int PlaySession::OnTick(lua_State* L)
    {
        auto& host = Host(L);
        if (!host.loadingRuntime || host.loadingRuntime->tick != LUA_NOREF)
            return luaL_error(L, "Register one tick function at startup");
        luaL_checktype(L, 1, LUA_TFUNCTION);
        lua_pushvalue(L, 1);
        host.loadingRuntime->tick = luaL_ref(L, LUA_REGISTRYINDEX);
        return 0;
    }

    int PlaySession::BoundLights(lua_State* L)
    {
        const char* type = luaL_checkstring(L, 1);
        const char* field = luaL_checkstring(L, 2);
        auto const& world = Host(L).world;
        lua_newtable(L);
        int count = 0;
        std::unordered_set<uint64_t> seen;
        for (auto const& component : world.components)
        {
            if (component.type != type)
                continue;
            for (auto const& f : component.fields)
            {
                if (f.name != field || f.type != ScriptFieldType::Light || !f.target || !seen.insert(f.target).second)
                    continue;
                auto it = std::find_if(world.lights.begin(), world.lights.end(),
                                       [&](auto const& light) { return light.documentID == f.target; });
                if (it == world.lights.end())
                    continue;
                // The initial runtime API keeps the topology of this world fixed for the VM's lifetime.
                *static_cast<size_t*>(lua_newuserdatauv(L, sizeof(size_t), 0)) = size_t(it - world.lights.begin());
                luaL_setmetatable(L, lightType);
                lua_rawseti(L, -2, ++count);
            }
        }
        return 1;
    }

    int PlaySession::GetPower(lua_State* L)
    {
        size_t i = LightIndex(L);
        if (std::string_view(luaL_checkstring(L, 2)) != "power")
            return luaL_error(L, "Expected a Light power property");
        auto& light = Host(L).world.lights[i];
        lua_pushnumber(L, light.sampledPower >= 0 ? light.sampledPower : light.light.power);
        return 1;
    }

    int PlaySession::SetPower(lua_State* L)
    {
        Host(L).RequireUpdate(L);
        auto& host = Host(L);
        size_t i = LightIndex(L);
        if (std::string_view(luaL_checkstring(L, 2)) != "power")
            return luaL_error(L, "Expected a Light power property");
        double power = luaL_checknumber(L, 3);
        if (!std::isfinite(power) || power < 0 || power > std::numeric_limits<float>::max())
            return luaL_error(L, "Light power must be finite and nonnegative");
        auto& value = host.world.lights[i].light.power;
        host.needsPublish |= value != float(power);
        value = float(power);
        return 0;
    }

    bool PlaySession::SetLocalPose(int index, Transform const& pose, std::string& error)
    {
        if (size_t(index) >= world.nodes.size() || HasBody(index))
        {
            error = "Expected a Play scene node with an editable local pose.";
            return false;
        }
        auto& node = world.nodes[index];
        node.AlignPose(pose);
        // Apply a scale edit to both the base pose and any sampled scale channel.
        for (int axis = 0; axis < 3; ++axis)
        {
            float previous = node.pose.scale[axis];
            if (previous == pose.scale[axis]) continue;
            if (previous != 0.f)
            {
                float factor = pose.scale[axis] / previous;
                node.rest.scale[axis] *= factor;
                node.animationScaleFactor[axis] *= factor;
            }
            else
                node.rest.scale[axis] = pose.scale[axis];
        }
        node.pose = pose;
        return PublishTransforms(error);
    }

    bool PlaySession::Evaluate(std::string& error, double dt)
    {
        float time = std::min(clipStart + float(ticks * tickSeconds), clipEnd);
        if (animators.empty() && players.clocks.empty() && ticks && lastSample == time)
            return true;
        SampleAnimators(dt);
        if (!timeline.Registered())
        {
            world.SamplePose({}, gameplaySamples);
            world.PropagateTransforms();
        }
        else if (!timeline.Evaluate(timelineVM, world, time, soloClip, error, &players, dt, gameplaySamples))
            return false;
        lastSample = time;
        needsPublish = true;
        return true;
    }

    bool PlaySession::Start(DocumentImage const& snapshot, const std::vector<std::filesystem::path>& runtimeEntries,
                            std::string& error, std::filesystem::path const& packageRoot, ProjectLibrary* library)
    {
        if (started || !runtimes.empty())
        {
            error = "This Play session already has a Lua VM";
            return false;
        }
        if (!DecodeDocument(snapshot, world))
        {
            error = "Could not instantiate the Play scene";
            return false;
        }
        for (auto const& c : world.components)
            if (c.type == "AudioPlayer")
            {
                String why;
                if (!audio.Add(c, library, why))
                {
                    error = why.c_str();
                    return false;
                }
            }
        world.MigrateTimeline();
        players.Sync(world, false);
        if (!StartAnimators(error))
            return false;
        if (world.AuditionOnOpen())
        {
            soloClip = 0;
            clipStart = world.clips.front().start;
            clipEnd = world.clips.front().end;
        }
        else
            clipEnd = world.Duration();
        if (soloClip >= 0 || !world.tracks.empty() || (!players.clocks.empty() && !world.clips.empty()))
        {
            if (packageRoot.empty())
            {
                error = "Animated Play sessions require the Timeline package";
                return false;
            }
            timeline.Discover(packageRoot);
            auto path = (packageRoot / "Timeline" / "sequence.lua").u8string();
            if (!timelineVM.Open(reinterpret_cast<const char*>(path.c_str()), TimelineEvaluator::Install, &timeline,
                                 error))
                return false;
            if (!timeline.Registered())
            {
                error = "Timeline package did not register a sequence evaluator";
                return false;
            }
        }
        if (!Evaluate(error))
            return false;
        std::vector<std::filesystem::path> entries;
        auto addEntry = [&](std::filesystem::path path)
        {
            path = path.lexically_normal();
            auto sameEntry = [&](auto const& other)
            {
                std::error_code ec;
                return path == other || std::filesystem::equivalent(path, other, ec);
            };
            if (std::none_of(entries.begin(), entries.end(), sameEntry))
                entries.push_back(std::move(path));
        };
        for (auto& path : runtimeEntries)
            addEntry(path);
        for (int i : world.order)
        {
            std::string_view tag(world.nodes[i].tag.c_str());
            if (!tag.starts_with("runtime:"))
                continue;
            auto name = tag.substr(8);
            if (packageRoot.empty() || name.empty() ||
                name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != name.npos)
            {
                error = "Invalid installed runtime package '" + std::string(name) + "'";
                return false;
            }
            addEntry(packageRoot / name / "runtime.lua");
        }
        for (auto const& path : entries)
        {
            auto utf8 = path.u8string();
            auto& rt = runtimes.emplace_back(std::make_unique<Runtime>());
            loadingRuntime = rt.get();
            bool loaded = rt->vm.Open(reinterpret_cast<const char*>(utf8.c_str()), Install, this, error);
            loadingRuntime = nullptr;
            if (!loaded)
                return false;
        }
        if (!StartBehaviours(library, error))
            return false;
        if ((!players.clocks.empty() || !animators.empty()) && !Evaluate(error))
            return false;
        if (physics)
        {
            physics->OptimizeBroadPhase();
            if (!PublishTransforms(error))
                return false;
        }
        world.SolveIK(simulated);
        started = true;
        return true;
    }

    bool PlaySession::Advance(double elapsed, bool step, std::string& error)
    {
        if (!started)
        {
            error = "Start the Play session before advancing it";
            return false;
        }
        audio.Update(paused);
        if (paused && !step)
        {
            pointerDelta = framePointerDelta = float3(0);
            return true;
        }
        double dt = paused ? tickSeconds : std::clamp(elapsed, 0.0, 0.1);
        if (dt <= 0)
            return true;
        inFrameUpdate = true;
        for (auto& instance : instances)
            if (!Callback(instance, "update", error, dt))
            {
                inFrameUpdate = false;
                return false;
            }
        inFrameUpdate = false;
        framePointerDelta = float3(0);
        for (auto& action : actions)
            action.framePressed = false;

        if (!paused)
            remainder += dt;
        while (paused ? step : remainder >= tickSeconds)
        {
            if (!paused)
                remainder -= tickSeconds;
            step = false;
            ++ticks;
            for (auto& rt : runtimes)
            {
                if (rt->tick == LUA_NOREF)
                    continue;
                auto* L = rt->vm.State();
                lua_rawgeti(L, LUA_REGISTRYINDEX, rt->tick);
                lua_pushnumber(L, tickSeconds);
                if (!rt->vm.Call(1, error))
                    return false;
            }
            for (auto& instance : instances)
                if (!Callback(instance, "fixed_update", error, tickSeconds))
                    return false;
            // Even a clipless rig must start from an unsolved pose on every tick.
            if ((!world.clips.empty() || !world.tracks.empty() || !world.constraints.empty()) &&
                !Evaluate(error, tickSeconds))
                return false;
            if (physics)
            {
                if (physics->Step(float(tickSeconds)) != Foundation::Physics::PhysicsStatus::Ok)
                {
                    error = "Jolt could not complete the physics step";
                    return false;
                }
                if (!PublishTransforms(error) || !DeliverContacts(error))
                    return false;
            }
            // Constraint targets can now observe the sampled animation and the latest physics step.
            for (auto& instance : instances)
                if (!Callback(instance, "late_update", error, tickSeconds))
                    return false;
            world.SolveIK(simulated);
            pointerDelta = float3(0);
            for (auto& action : actions)
                action.pressed = false;
        }
        return true;
    }
} // namespace Editor
