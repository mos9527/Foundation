#include <cmath>
#include "PlaySession.hpp"

namespace Editor
{
    namespace
    {
        constexpr char animatorType[] = "Foundation.Play.Animator", clipType[] = "Foundation.Play.Clip";

        constexpr char boneType[] = "Foundation.Play.Bone", ikType[] = "Foundation.Play.IK";

        float3 XYZ(lua_State* L, int first)
        {
            float3 v;
            for (int i = 0; i < 3; ++i)
                v[i] = float(luaL_checknumber(L, first + i));
            luaL_argcheck(L, std::isfinite(dot(v, v)), first, "expected finite world coordinates");
            return v;
        }

        int PushPoint(lua_State* L, float3 v)
        {
            lua_pushnumber(L, v.x);
            lua_pushnumber(L, v.y);
            lua_pushnumber(L, v.z);
            return 3;
        }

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

    void PlaySession::Motion::Sample(SceneData const& scene, double weight, Vector<ClipSample>& samples) const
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
        usingTree = false;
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

    void PlaySession::Animator::MixTree(const SceneData& scene)
    {
        current.parts.clear();
        current.duration = 0;
        size_t i = 0;
        auto visit = [&](auto&& recurse, double weight) -> void
        {
            auto& node = tree[i++];
            if (!node.parameter.empty())
            {
                recurse(recurse, weight * (1. - node.value));
                recurse(recurse, weight * node.value);
            }
            else if (weight > 0)
            {
                int index = bindings.at(node.clip);
                auto& c = scene.clips[index];
                current.parts.push_back({index, weight});
                current.duration += weight * (double(c.end) - c.start);
            }
        };
        visit(visit, 1.);
        usingTree = true;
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

    bool PlaySession::StartAnimators(String& error)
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
                                       component.owner, field.target);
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
            if (auto issue = world.MixerError(component.owner, component.mixer))
            {
                error = Format("Animator on node #{}: {}", component.owner, issue).c_str();
                return false;
            }
            state.tree = component.mixer.tree;
            for (auto& n : state.tree)
                if (n.parameter.empty())
                    ResolveMotion(state, component.owner, n.clip);
            for (auto& layer : component.mixer.layers)
            {
                auto& l = state.layers.emplace_back();
                l.settings = layer;
                l.clip = ResolveMotion(state, component.owner, layer.clip);
                world.CompileMask(l.clip, layer.mask, l.weights);
            }
            if (!state.tree.empty())
                state.MixTree(world);
            else if (state.initial >= 0)
                state.Play(state.initial, world, 0, 0);
            else if (!state.layers.empty())
            {
                auto& clip = world.clips[state.layers.front().clip];
                state.current.duration = double(clip.end) - clip.start;
            }
            state.playing = state.contributing = autoplay && state.current.duration > 0;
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
            // Layers share the normalized cycle of the base motion, even as its duration changes.
            for (auto& l : a.layers)
            {
                if (l.settings.weight <= 0)
                    continue;
                using Mode = ClipSample::Mode;
                auto mode = !l.settings.additive ? Mode::Override
                    : l.settings.firstFrame      ? Mode::FromFirst
                                                 : Mode::Additive;
                auto& clip = world.clips[l.clip];
                gameplaySamples.push_back({l.clip, std::lerp(clip.start, clip.end, float(a.current.phase)),
                                           l.settings.weight, mode, l.weights});
            }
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
        luaL_newmetatable(L, ikType);
        lua_newtable(L);
        for (auto name : {"target", "pole", "weight", "reachable"})
        {
            lua_pushvalue(L, 1);
            lua_pushstring(L, name);
            lua_pushcclosure(L, ControlIK, 2);
            lua_setfield(L, -2, name);
        }
        lua_setfield(L, -2, "__index");
        lua_pushstring(L, ikType);
        lua_setfield(L, -2, "__metatable");
        lua_pop(L, 1);
        luaL_newmetatable(L, animatorType);
        lua_newtable(L);
        for (auto name :
             {"play",      "pause", "stop", "playing", "loop",      "speed", "duration", "time",     "phase", "seek",
              "crossfade", "blend", "bone", "tree",    "parameter", "layer", "mask",     "two_bone", "aim",   "ik"})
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

    int PlaySession::NodePosition(lua_State* L)
    {
        auto& host = Host(L);
        auto node = host.nodeIndices.find(uint64_t(luaL_checkinteger(L, 1)));
        if (node == host.nodeIndices.end())
            return luaL_error(L, "Expected a live Node");
        return PushPoint(L, float3(host.world.nodes[node->second].world[3]));
    }

    int PlaySession::ShapeWeights(lua_State* L, bool list, bool write)
    {
        auto& host = Host(L);
        auto node = host.nodeIndices.find(uint64_t(luaL_checkinteger(L, 1)));
        if (node == host.nodeIndices.end())
            return luaL_error(L, "Expected a live Node");
        auto& keys = host.world.nodes[node->second].shapeKeys;
        if (list)
        {
            lua_createtable(L, int(keys.size()), 0);
            for (size_t i = 0; i < keys.size(); ++i)
            {
                lua_pushstring(L, keys[i].name.c_str());
                lua_rawseti(L, -2, i + 1);
            }
            return 1;
        }
        auto it = std::ranges::find(keys, StringView(luaL_checkstring(L, 2)), &ShapeKey::name);
        if (it == keys.end())
            return luaL_argerror(L, 2, "unknown shape key on this node");
        if (!write)
        {
            lua_pushnumber(L, it->Value());
            return 1;
        }
        host.RequireUpdate(L);
        if (lua_isnil(L, 3))
            it->overrideWeight.reset();
        else
        {
            float weight = float(luaL_checknumber(L, 3));
            luaL_argcheck(L, std::isfinite(weight), 3, "expected a finite weight or nil");
            it->overrideWeight = weight;
        }
        host.needsPublish = true;
        return 0;
    }

    int PlaySession::SetNodePose(lua_State* L)
    {
        Host(L).RequireUpdate(L);
        auto& host = Host(L);
        auto node = host.nodeIndices.find(uint64_t(luaL_checkinteger(L, 1)));
        if (node == host.nodeIndices.end() || host.HasBody(node->second))
            return luaL_error(L, "Expected a live node without a physics body");
        auto pose = host.world.nodes[node->second].pose;
        pose.position = XYZ(L, 2);
        if (lua_gettop(L) > 4)
        {
            auto xyz = XYZ(L, 5);
            pose.rotation = {xyz.x, xyz.y, xyz.z, float(luaL_checknumber(L, 8))};
            float norm = dot(pose.rotation, pose.rotation);
            luaL_argcheck(L, std::isfinite(norm) && norm > 1e-12f, 5, "expected a finite, nonzero quaternion");
            pose.rotation = normalize(pose.rotation);
        }
        String error;
        if (!host.SetLocalPose(node->second, pose, error))
            return luaL_error(L, "%s", error.c_str());
        return 0;
    }

    int PlaySession::RayCast(lua_State* L)
    {
        using namespace Foundation::Physics;
        auto& host = Host(L);
        PhysicsRayDesc ray{.origin = XYZ(L, 1), .direction = XYZ(L, 4), .maxDistance = float(Number(L, 7, 1e9))};
        luaL_argcheck(L, length(ray.direction) > 1e-6f, 4, "expected nonzero direction");
        luaL_argcheck(L, ray.maxDistance > 0, 7, "expected positive distance");
        StringView group(luaL_optstring(L, 8, "all"));
        if (group == "static")
            ray.layerMask = 1u << kPhysicsLayerNonMoving;
        else if (group == "moving")
            ray.layerMask = 1u << kPhysicsLayerMoving;
        else if (group != "all")
            return luaL_error(L, "Expected static, moving or all");
        PhysicsRayHit hit;
        auto result = host.physics ? host.physics->RayCast(ray, hit) : PhysicsStatus::NoHit;
        if (result == PhysicsStatus::NoHit)
        {
            lua_pushnil(L);
            return 1;
        }
        if (result != PhysicsStatus::Ok || hit.body.index >= host.bodyNodes.size() ||
            host.bodyNodes[hit.body.index] < 0)
            return luaL_error(L, "Invalid physics query result");
        PushPoint(L, hit.position);
        PushPoint(L, hit.normal);
        lua_pushinteger(L, host.world.nodes[host.bodyNodes[hit.body.index]].documentID);
        lua_pushnumber(L, hit.distance);
        return 8;
    }

    int PlaySession::ControlIK(lua_State* L)
    {
        auto& host = Host(L);
        auto i = *static_cast<size_t*>(luaL_checkudata(L, 1, ikType));
        if (i >= host.world.constraints.size())
            return luaL_error(L, "Expired IK constraint");
        auto& k = host.world.constraints[i];
        StringView method(lua_tostring(L, lua_upvalueindex(2)));
        if (lua_gettop(L) > 1)
            host.RequireUpdate(L);
        if (method == "weight")
        {
            if (!lua_isnone(L, 2))
                k.weight = float(Number(L, 2, 1));
            lua_pushnumber(L, k.weight);
            return 1;
        }
        if (method == "reachable")
        {
            if (k.sampled)
                lua_pushboolean(L, k.reachable);
            else
                lua_pushnil(L);
            return 1;
        }
        bool pole = method == "pole";
        if (pole && k.middle < 0)
            return luaL_error(L, "An aim constraint has no pole");
        auto& source = pole ? k.pole : k.target;
        auto& point = pole ? k.bend : k.point;
        auto& enabled = pole ? k.usePole : k.enabled;
        if (lua_gettop(L) == 1)
        {
            if (!enabled)
                return 0;
            return PushPoint(L, source >= 0 ? float3(host.world.nodes[source].world[3]) : point);
        }
        if (lua_gettop(L) == 2 && lua_isnil(L, 2))
        {
            source = -1;
            enabled = false;
            return 0;
        }
        if (lua_gettop(L) == 2)
        {
            auto node = host.nodeIndices.find(uint64_t(luaL_checkinteger(L, 2)));
            if (node == host.nodeIndices.end())
                return luaL_error(L, "Expected a live Node or three coordinates");
            source = node->second;
        }
        else
        {
            point = XYZ(L, 2);
            source = -1;
        }
        enabled = true;
        return 0;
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
        StringView method(lua_tostring(L, lua_upvalueindex(2)));
        if (method != "ik" && method != "bone" && method != "playing" && method != "duration" && method != "time" &&
            !((method == "loop" || method == "speed" || method == "phase") && lua_isnone(L, 2)) &&
            !((method == "layer" || method == "parameter") && lua_isnone(L, 3)))
            host.RequireUpdate(L);
        if (method == "ik" || method == "two_bone" || method == "aim")
        {
            auto& constraints = host.world.constraints;
            auto push = [&](size_t index)
            {
                *static_cast<size_t*>(lua_newuserdatauv(L, sizeof(size_t), 0)) = index;
                luaL_setmetatable(L, ikType);
                return 1;
            };
            if (method == "ik")
            {
                auto name = luaL_checkstring(L, 2);
                for (size_t i = 0; i < constraints.size(); ++i)
                    if (*name && constraints[i].owner == owner && constraints[i].name == name)
                        return push(i);
                lua_pushnil(L);
                return 1;
            }
            auto joint = [&](int index)
            {
                int i = *static_cast<int*>(luaL_checkudata(L, index, boneType));
                int root = host.world.AnimatorFor(i);
                luaL_argcheck(L, root >= 0 && host.world.nodes[root].documentID == owner, index,
                              "expected a bone on this Animator");
                return i;
            };
            bool aim = method == "aim";
            int root = joint(2), tip = root;
            float3 axis(0, 0, 1);
            if (!aim)
            {
                int mid = joint(3);
                tip = joint(4);
                if (host.world.nodes[tip].parent != mid || host.world.nodes[mid].parent != root)
                    return luaL_error(L, "Expected consecutive upper, middle and tip bones");
            }
            else if (!lua_isnone(L, 3))
            {
                axis = XYZ(L, 3);
                luaL_argcheck(L, length(axis) > 1e-6f, 3, "expected a nonzero local aim axis");
                axis = normalize(axis);
            }
            for (size_t i = 0; i < constraints.size(); ++i)
            {
                auto& k = constraints[i];
                if (k.owner == owner && k.name.empty() && k.tip == tip && (k.middle < 0) == aim)
                {
                    k.axis = axis;
                    return push(i);
                }
            }
            auto& k = constraints.emplace_back();
            if (auto issue =
                    host.world.BindIK(owner, {.joint = host.world.nodes[tip].documentID, .axis = aim ? 5 : 0}, &k))
            {
                constraints.pop_back();
                return luaL_error(L, "%s", issue);
            }
            k.axis = axis;
            return push(constraints.size() - 1);
        }
        if (method == "tree")
        {
            if (a.tree.empty())
                return luaL_error(L, "Animator has no blend tree");
            a.MixTree(host.world);
            a.fade = 0;
            a.playing = a.contributing = true;
            return 0;
        }
        if (method == "parameter")
        {
            auto name = luaL_checkstring(L, 2);
            auto n = std::ranges::find(a.tree, name, &BlendNode::parameter);
            if (!*name || n == a.tree.end())
                return luaL_error(L, "Unknown blend parameter");
            if (!lua_isnone(L, 3))
            {
                n->value = float(Number(L, 3, 1));
                if (a.usingTree)
                    a.MixTree(host.world);
            }
            lua_pushnumber(L, n->value);
            return 1;
        }
        if (method == "layer" || method == "mask")
        {
            auto name = luaL_checkstring(L, 2);
            auto l = std::ranges::find_if(a.layers, [&](auto& item) { return item.settings.name == name; });
            if (l == a.layers.end())
                return luaL_error(L, "Unknown Animator layer");
            if (method == "layer")
            {
                if (!lua_isnone(L, 3))
                    l->settings.weight = float(Number(L, 3, 1));
                lua_pushnumber(L, l->settings.weight);
                return 1;
            }
            auto& mask = l->settings.mask;
            if (lua_isnil(L, 3))
                mask.clear();
            else
            {
                auto index = *static_cast<int*>(luaL_checkudata(L, 3, boneType));
                int root = host.world.AnimatorFor(index);
                if (root < 0 || host.world.nodes[root].documentID != owner)
                    return luaL_error(L, "Mask bone belongs to another Animator");
                auto id = host.world.nodes[index].documentID;
                auto entry = std::ranges::find(mask, id, &BoneWeight::bone);
                if (lua_isnil(L, 4))
                {
                    if (entry != mask.end())
                        mask.erase(entry);
                }
                else
                {
                    auto w = float(Number(L, 4, 1));
                    if (!lua_isnone(L, 5))
                        luaL_checktype(L, 5, LUA_TBOOLEAN);
                    auto& b = entry == mask.end() ? mask.emplace_back() : *entry;
                    b = {id, w, bool(lua_isnone(L, 5) || lua_toboolean(L, 5))};
                }
            }
            host.world.CompileMask(l->clip, mask, l->weights);
            return 0;
        }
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
            if (motion.duration <= 0)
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
            a.usingTree = false;
            a.fade = 0;
            a.playing = a.contributing = true;
        }
        else if (method == "play" && lua_isnone(L, 2))
        {
            if (motion.duration <= 0)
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
