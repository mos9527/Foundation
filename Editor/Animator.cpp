#include <cmath>
#include "PlaySession.hpp"

namespace Editor
{
    namespace
    {
        constexpr char animatorType[] = "Foundation.Play.Animator", clipType[] = "Foundation.Play.Clip";

        constexpr char boneType[] = "Foundation.Play.Bone";

        double Number(lua_State* L, int argument, double max)
        {
            double n = luaL_checknumber(L, argument);
            luaL_argcheck(L, std::isfinite(n) && n >= 0 && n <= max, argument, "value out of range");
            return n;
        }
    } // namespace

    void PlaySession::Motion::Advance(double seconds, bool loop)
    {
        if (duration <= 0 || seconds <= 0)
            return;
        phase += seconds / duration;
        phase = loop ? std::fmod(phase, 1.) : std::min(phase, 1.);
    }

    void PlaySession::Motion::Sample(SceneData const& scene, double weight, std::vector<ClipSample>& samples) const
    {
        for (auto& part : parts)
        {
            auto& clip = scene.clips[part.clip];
            if (part.weight * weight > 0)
                samples.push_back(
                    {part.clip, std::lerp(clip.start, clip.end, float(phase)), float(part.weight * weight)});
        }
    }

    void PlaySession::Animator::Play(int clip, const SceneData& scene, double transition, double phase)
    {
        if (contributing && transition > 0)
        {
            if (fade > 0)
            {
                // Take an interrupted fade from its actual blended pose, excluding Timeline overrides.
                double weight = elapsed / fade;
                if (interrupted.empty())
                    outgoing.Sample(scene, 1 - weight, interrupted);
                else
                    for (auto& sample : interrupted)
                        sample.influence *= float(1 - weight);
                current.Sample(scene, weight, interrupted);
                std::erase_if(interrupted, [](auto& sample) { return sample.influence < 1e-7f; });
            }
            else
            {
                interrupted.clear();
                std::swap(current, outgoing);
            }
            fade = transition;
        }
        else
            fade = 0;
        elapsed = 0;
        current.parts.clear();
        current.parts.push_back({clip, 1});
        current.duration = double(scene.clips[clip].end) - scene.clips[clip].start;
        current.phase = phase;
        playing = contributing = true;
    }

    // Resolve each requested take once per rig. Unrelated clips never enter the animator's cache.
    int PlaySession::ResolveMotion(Animator& state, uint64_t owner, uint64_t clip)
    {
        auto [it, inserted] = state.bindings.try_emplace(clip, -1);
        if (inserted)
            if (auto source = clipIndices.find(clip); source != clipIndices.end())
                it->second = world.AnimatorClip(owner, source->second);
        return it->second;
    }

    bool PlaySession::StartAnimators(std::string& error)
    {
        for (size_t i = 0; i < world.clips.size(); ++i)
            clipIndices.emplace(world.clips[i].documentID, int(i));
        for (auto& component : world.components)
        {
            if (component.type != "Animator")
                continue;
            auto& state = animators[component.owner];
            bool autoplay = true;
            for (auto& field : component.fields)
            {
                if (field.name == "clip" && field.target)
                {
                    state.initial = ResolveMotion(state, component.owner, field.target);
                    if (state.initial < 0)
                    {
                        error = Format("Animator on node #{} needs a playable clip bound to its hierarchy (clip #{}).",
                                       component.owner, field.target)
                                    .c_str();
                        return false;
                    }
                }
                if (field.name == "loop")
                    state.loop = field.boolean;
                if (field.name == "autoplay")
                    autoplay = field.boolean;
                if (field.name == "speed")
                    state.speed = field.number;
            }
            if (!std::isfinite(state.speed) || state.speed < 0 || state.speed > 100)
            {
                error = "Animator speed must be between 0 and 100";
                return false;
            }
            if (autoplay && state.initial >= 0)
                state.Play(state.initial, world, 0, 0);
        }
        return true;
    }

    void PlaySession::SampleAnimators(double dt)
    {
        gameplaySamples.clear();
        for (auto& [owner, a] : animators)
        {
            if (!a.contributing)
                continue;
            if (a.playing)
            {
                a.current.Advance(dt * a.speed, a.loop);
                if (a.fade > 0)
                {
                    if (a.interrupted.empty())
                        a.outgoing.Advance(dt * a.speed, a.loop);
                    a.elapsed += dt;
                    if (a.elapsed >= a.fade)
                        a.fade = 0;
                }
                if (!a.loop && a.current.phase >= 1 && !a.fade)
                    a.playing = false;
            }
            double weight = a.fade > 0 ? a.elapsed / a.fade : 1;
            if (a.fade > 0)
            {
                if (a.interrupted.empty())
                    a.outgoing.Sample(world, 1 - weight, gameplaySamples);
                else
                    for (auto sample : a.interrupted)
                    {
                        sample.influence *= float(1 - weight);
                        gameplaySamples.push_back(sample);
                    }
            }
            a.current.Sample(world, weight, gameplaySamples);
        }
    }

    void PlaySession::InstallAnimator(lua_State* L)
    {
        luaL_newmetatable(L, clipType);
        lua_pushstring(L, clipType);
        lua_setfield(L, -2, "__metatable");
        lua_pop(L, 1);
        luaL_newmetatable(L, boneType);
        lua_newtable(L);
        lua_pushvalue(L, 1);
        lua_pushcclosure(L, BonePosition, 1);
        lua_setfield(L, -2, "position");
        lua_setfield(L, -2, "__index");
        lua_pushstring(L, boneType);
        lua_setfield(L, -2, "__metatable");
        lua_pop(L, 1);
        luaL_newmetatable(L, animatorType);
        lua_newtable(L);
        for (auto name : {"play", "pause", "stop", "playing", "loop", "speed", "duration", "time", "phase", "seek",
                          "crossfade", "blend", "bone"})
        {
            lua_pushvalue(L, 1);
            lua_pushstring(L, name);
            lua_pushcclosure(L, ControlAnimator, 2);
            lua_setfield(L, -2, name);
        }
        lua_setfield(L, -2, "__index");
        lua_pushstring(L, animatorType);
        lua_setfield(L, -2, "__metatable");
        lua_pop(L, 1);
        lua_pushvalue(L, 1);
        lua_pushcclosure(L, NodeAnimator, 1);
        lua_setfield(L, -2, "animator");
    }

    void PlaySession::PushClip(lua_State* L, uint64_t id)
    {
        if (!id)
        {
            lua_pushnil(L);
            return;
        }
        *static_cast<uint64_t*>(lua_newuserdatauv(L, sizeof(uint64_t), 0)) = id;
        luaL_setmetatable(L, clipType);
    }

    int PlaySession::NodeAnimator(lua_State* L)
    {
        auto owner = uint64_t(luaL_checkinteger(L, 1));
        if (!Host(L).animators.contains(owner))
        {
            lua_pushnil(L);
            lua_pushliteral(L, "Node has no Animator component");
            return 2;
        }
        *static_cast<uint64_t*>(lua_newuserdatauv(L, sizeof(uint64_t), 0)) = owner;
        luaL_setmetatable(L, animatorType);
        return 1;
    }

    int PlaySession::BonePosition(lua_State* L)
    {
        int index = *static_cast<int*>(luaL_checkudata(L, 1, boneType));
        auto& position = Host(L).world.nodes[index].world[3];
        lua_pushnumber(L, position.x);
        lua_pushnumber(L, position.y);
        lua_pushnumber(L, position.z);
        return 3;
    }

    int PlaySession::ControlAnimator(lua_State* L)
    {
        auto& host = Host(L);
        auto owner = *static_cast<uint64_t*>(luaL_checkudata(L, 1, animatorType));
        auto it = host.animators.find(owner);
        if (it == host.animators.end())
            return luaL_error(L, "Expired Animator");
        auto& a = it->second;
        auto& motion = a.current;
        auto resolve = [&](int index)
        {
            auto id = *static_cast<uint64_t*>(luaL_checkudata(L, index, clipType));
            int binding = host.ResolveMotion(a, owner, id);
            if (binding < 0)
                luaL_error(L, "Clip #%I has no playable binding on Animator node #%I", lua_Integer(id),
                           lua_Integer(owner));
            return binding;
        };
        std::string_view method(lua_tostring(L, lua_upvalueindex(2)));
        if (method == "bone")
        {
            auto id = uint64_t(luaL_checkinteger(L, 2));
            auto found = host.nodeIndices.find(id);
            if (found != host.nodeIndices.end() && host.world.nodes[found->second].joint)
            {
                int root = host.world.AnimatorFor(found->second);
                if (root >= 0 && host.world.nodes[root].documentID == owner)
                {
                    *static_cast<int*>(lua_newuserdatauv(L, sizeof(int), 0)) = found->second;
                    luaL_setmetatable(L, boneType);
                    return 1;
                }
            }
            lua_pushnil(L);
            lua_pushliteral(L, "Expected a joint in this Animator hierarchy");
            return 2;
        }
        if (method == "playing" || method == "loop")
        {
            if (method == "loop" && !lua_isnone(L, 2))
            {
                luaL_checktype(L, 2, LUA_TBOOLEAN);
                a.loop = lua_toboolean(L, 2);
            }
            lua_pushboolean(L, method == "playing" ? a.playing : a.loop);
            return 1;
        }
        if (method == "speed")
        {
            if (!lua_isnone(L, 2))
                a.speed = Number(L, 2, 100);
            lua_pushnumber(L, a.speed);
            return 1;
        }
        if (method == "duration" || method == "time" || (method == "phase" && lua_isnone(L, 2)))
        {
            lua_pushnumber(L,
                           method == "duration"   ? motion.duration
                               : method == "time" ? motion.phase * motion.duration
                                                  : motion.phase);
            return 1;
        }
        if (method == "pause")
            a.playing = false;
        else if (method == "stop")
        {
            a.contributing = a.playing = false;
            a.fade = motion.phase = 0;
        }
        else if (method == "seek" || method == "phase")
        {
            if (motion.parts.empty())
                return luaL_error(L, "Play a clip before seeking");
            double value = luaL_checknumber(L, 2);
            luaL_argcheck(L, std::isfinite(value), 2, "expected a finite value");
            motion.phase = std::clamp(method == "seek" ? value / motion.duration : value, 0., 1.);
            a.fade = 0;
            a.contributing = true;
            a.playing = false;
        }
        else if (method == "blend")
        {
            // Validate into scratch space first. Failed calls leave the live pose and clock untouched.
            luaL_checktype(L, 2, LUA_TTABLE);
            a.pending.parts.clear();
            double total = 0;
            for (size_t i = 1, n = lua_rawlen(L, 2); i <= n; ++i)
            {
                lua_rawgeti(L, 2, i);
                luaL_checktype(L, -1, LUA_TTABLE);
                lua_rawgeti(L, -1, 1);
                int clip = resolve(-1);
                lua_rawgeti(L, -2, 2);
                double weight = Number(L, -1, std::numeric_limits<float>::max());
                if (weight > 0)
                    a.pending.parts.push_back({clip, weight});
                total += weight;
                lua_pop(L, 3);
            }
            luaL_argcheck(L, total > 0, 2, "expected a positive total weight");
            a.pending.duration = 0;
            for (auto& part : a.pending.parts)
            {
                part.weight /= total;
                auto& clip = host.world.clips[part.clip];
                a.pending.duration += part.weight * (double(clip.end) - clip.start);
            }
            a.pending.phase = motion.phase;
            std::swap(a.pending, motion);
            a.fade = 0;
            a.playing = a.contributing = true;
        }
        else if (method == "play" && lua_isnone(L, 2))
        {
            if (motion.parts.empty())
            {
                if (a.initial < 0)
                    return luaL_error(L, "Animator has no initial clip");
                a.Play(a.initial, host.world, 0, 0);
            }
            if (motion.phase >= 1)
                motion.phase = 0;
            a.playing = a.contributing = true;
        }
        else
        {
            int clip = resolve(2);
            double fade = method == "crossfade" ? Number(L, 3, std::numeric_limits<float>::max()) : 0;
            int start = method == "crossfade" ? 4 : 3;
            double phase = lua_isnoneornil(L, start) ? 0 : Number(L, start, 1);
            a.Play(clip, host.world, fade, phase);
        }
        return 0;
    }
} // namespace Editor
