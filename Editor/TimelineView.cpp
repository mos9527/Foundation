#include <algorithm>
#include <cmath>
#include <cstring>
#include "ScriptPackage.hpp"

namespace Editor
{
    namespace
    {
        void Integer(lua_State* L, const char* key, lua_Integer value)
        {
            lua_pushinteger(L, value);
            lua_setfield(L, -2, key);
        }
        void Number(lua_State* L, const char* key, float value)
        {
            lua_pushnumber(L, value);
            lua_setfield(L, -2, key);
        }
        void Flag(lua_State* L, const char* key, bool value)
        {
            lua_pushboolean(L, value);
            lua_setfield(L, -2, key);
        }
        void Text(lua_State* L, const char* key, const char* value)
        {
            lua_pushstring(L, value);
            lua_setfield(L, -2, key);
        }
        void Row(lua_State* L, const ScriptContext& ctx, uint64_t id, int fields)
        {
            lua_createtable(L, 0, fields + 2);
            Integer(L, "document", ctx.generation);
            Integer(L, "id", id);
        }
        uint64_t ID(lua_State* L, const ScriptContext& ctx, int index)
        {
            luaL_checktype(L, index, LUA_TTABLE);
            lua_getfield(L, index, "document");
            lua_getfield(L, index, "id");
            auto generation = uint64_t(luaL_checkinteger(L, -2)), id = uint64_t(luaL_checkinteger(L, -1));
            lua_pop(L, 2);
            luaL_argcheck(L, generation == ctx.generation && id, index, "expired animation reference");
            return id;
        }
        template <class T>
        int Resolve(lua_State* L, const Vector<T>& rows, uint64_t id)
        {
            auto it = std::ranges::find(rows, id, &T::documentID);
            if (it == rows.end())
                luaL_error(L, "animation record no longer exists");
            return int(it - rows.begin());
        }
        int ResolveTrack(lua_State* L, ScriptContext& ctx, int index)
        {
            int track = Resolve(L, ctx.scene.tracks, ID(L, ctx, index));
            auto* player = ctx.scene.Player(ctx.animation->player);
            if (ctx.scene.tracks[track].sequence != (player ? player->timeline.sequence : 0))
                luaL_error(L, "track belongs to a different sequence");
            return track;
        }
        void ResolveStrip(lua_State* L, const ScriptContext& ctx, int index, int& track, int& strip)
        {
            auto id = ID(L, ctx, index);
            lua_getfield(L, index, "track");
            auto parent = uint64_t(luaL_checkinteger(L, -1));
            lua_pop(L, 1);
            track = Resolve(L, ctx.scene.tracks, parent);
            auto* player = ctx.scene.Player(ctx.animation->player);
            if (ctx.scene.tracks[track].sequence != (player ? player->timeline.sequence : 0))
                luaL_error(L, "strip belongs to a different sequence");
            strip = Resolve(L, ctx.scene.tracks[track].strips, id);
        }
        float Finite(lua_State* L, int index)
        {
            float value = float(luaL_checknumber(L, index));
            luaL_argcheck(L, std::isfinite(value), index, "expected a finite value");
            return value;
        }
    } // namespace

    int TimelineView::Snapshot(lua_State* L, ScriptContext& ctx)
    {
        auto const& v = *ctx.animation;
        auto const& scene = ctx.scene;
        lua_createtable(L, 0, 16);
        Integer(L, "document", ctx.generation);
        Text(L, "name", scene.name.c_str());
        Text(L, "filter", v.filter);
        Flag(L, "live", v.live);
        Flag(L, "paused", v.paused);
        Flag(L, "solo", v.solo);
        Flag(L, "bones", v.bones);
        Number(L, "time", v.time);
        auto* current = scene.Player(v.player);
        auto sequence = current ? current->timeline.sequence : 0;
        Number(L, "duration", scene.Duration(sequence));
        Flag(L, "pinned", v.pinned);
        Text(L, "status", v.status);
        if (current)
            Integer(L, "player", current->documentID);
        int count = 0;
        Map<uint64_t, String> sequences(GLOBAL_ALLOC);
        lua_newtable(L);
        for (auto const& c : scene.components)
        {
            if (c.type != "Timeline")
                continue;
            auto node = std::ranges::find(scene.nodes, c.owner, &Node::documentID);
            if (node == scene.nodes.end())
                continue;
            auto const& p = c.timeline;
            auto label = Format("{} (#{})", node->name, c.owner);
            sequences.try_emplace(p.sequence, Format("{} / #{}", node->name, p.sequence));
            Row(L, ctx, c.documentID, 9);
            Text(L, "name", label.c_str());
            Integer(L, "owner", c.owner);
            Integer(L, "sequence", p.sequence);
            Flag(L, "autoplay", p.autoplay);
            Flag(L, "loop", p.loop);
            Number(L, "speed", p.speed);
            Number(L, "offset", p.offset);
            Integer(L, "priority", p.priority);
            lua_rawseti(L, -2, ++count);
        }
        lua_setfield(L, -2, "players");
        for (auto& t : scene.tracks)
            if (t.sequence && !sequences.contains(t.sequence))
                sequences.emplace(t.sequence, Format("Unassigned #{}", t.sequence));
        lua_newtable(L);
        count = 0;
        for (auto& [id, label] : sequences)
        {
            Row(L, ctx, id, 1);
            Text(L, "name", label.c_str());
            lua_rawseti(L, -2, ++count);
        }
        lua_setfield(L, -2, "sequences");
        if (size_t(v.clip) < scene.clips.size())
            Integer(L, "clip", scene.clips[v.clip].documentID);
        if (size_t(v.track) < scene.tracks.size() && scene.tracks[v.track].sequence == sequence)
        {
            auto& track = scene.tracks[v.track];
            Integer(L, "track", track.documentID);
            if (size_t(v.strip) < track.strips.size())
                Integer(L, "strip", track.strips[v.strip].documentID);
        }
        lua_createtable(L, int(scene.clips.size()), 0);
        int index = 0;
        for (auto& clip : scene.clips)
        {
            Row(L, ctx, clip.documentID, 4);
            Text(L, "name", clip.name.c_str());
            if (clip.targetRoot)
            {
                Integer(L, "target", clip.targetRoot);
                Text(L, "asset", clip.assetID.c_str());
                Text(L, "part", clip.part.c_str());
            }
            if (!clip.issue.empty())
                Text(L, "issue", clip.issue.c_str());
            Number(L, "start", clip.start);
            Number(L, "finish", clip.end);
            Integer(L, "channels", clip.channels.size());
            lua_rawseti(L, -2, ++index);
        }
        lua_setfield(L, -2, "clips");
        lua_newtable(L);
        count = 0;
        for (auto& light : scene.lights)
        {
            if (size_t(light.node) >= scene.nodes.size())
                continue;
            Row(L, ctx, light.documentID, 1);
            Text(L, "name", scene.nodes[light.node].name.c_str());
            lua_rawseti(L, -2, ++count);
        }
        lua_setfield(L, -2, "lights");
        lua_createtable(L, int(scene.tracks.size()), 0);
        index = 0;
        for (auto& track : scene.tracks)
        {
            if (track.sequence != sequence)
                continue;
            Row(L, ctx, track.documentID, 3);
            Text(L, "name", track.name.c_str());
            Flag(L, "mute", track.mute);
            auto& data = track.data;
            if (!data.type.empty())
            {
                Text(L, "type", data.type.c_str());
                Number(L, "start", data.start);
                Number(L, "finish", data.end);
                if (auto target = data.Target(v.player))
                    Integer(L, "target", target);
                lua_newtable(L);
                for (auto& p : data.parameters)
                    Number(L, p.name.c_str(), p.value);
                lua_setfield(L, -2, "parameters");
                lua_newtable(L);
                int j = 0;
                for (auto& marker : data.markers)
                {
                    lua_newtable(L);
                    Number(L, "time", marker.time);
                    Text(L, "name", marker.name.c_str());
                    lua_rawseti(L, -2, ++j);
                }
                lua_setfield(L, -2, "markers");
            }
            lua_createtable(L, int(track.strips.size()), 0);
            int child = 0;
            for (auto& s : track.strips)
            {
                Row(L, ctx, s.documentID, 9);
                Integer(L, "track", track.documentID);
                int bound = current ? scene.BoundClip(*current, s.clip) : s.clip;
                Integer(L, "slot", scene.clips[s.clip].documentID);
                Flag(L, "unbound", bound < 0);
                Integer(L, "clip", scene.clips[bound < 0 ? s.clip : bound].documentID);
                Number(L, "start", s.start);
                Number(L, "finish", s.end);
                Number(L, "clip_start", s.clipStart);
                Number(L, "clip_end", s.clipEnd);
                auto const& source = scene.clips[bound < 0 ? s.clip : bound];
                Flag(L, "outside_source", s.clipStart < source.start || s.clipEnd > source.end);
                Number(L, "rate", s.rate);
                Number(L, "influence", s.influence);
                Flag(L, "cyclic", s.cyclic);
                lua_rawseti(L, -2, ++child);
            }
            lua_setfield(L, -2, "strips");
            lua_rawseti(L, -2, ++index);
        }
        lua_setfield(L, -2, "tracks");
        return 1;
    }

    int TimelineView::Roots(lua_State* L, ScriptContext& ctx)
    {
        const auto& scene = ctx.scene;
        lua_newtable(L);
        int count = 0;
        if (ctx.library)
            for (int i : scene.order)
            {
                auto& node = scene.nodes[i];
                if (node.instanceRoot ? node.instanceRoot != node.documentID : node.parent >= 0 && i != ctx.selected)
                    continue;
                Row(L, ctx, node.documentID, 1);
                Text(L, "name", node.name.c_str());
                lua_rawseti(L, -2, ++count);
            }
        return 1;
    }

    int TimelineView::Channels(lua_State* L, ScriptContext& ctx)
    {
        auto& scene = ctx.scene;
        int clip = Resolve(L, scene.clips, ID(L, ctx, 2));
        auto& rows = scene.clips[clip].channels;
        auto first = luaL_checkinteger(L, 3), count = luaL_checkinteger(L, 4);
        luaL_argcheck(L, first >= 1 && count >= 0, 3, "invalid channel range");
        float lo = Finite(L, 5), hi = Finite(L, 6);
        luaL_argcheck(L, lo <= hi, 5, "invalid time range");
        size_t start = std::min(rows.size(), size_t(first - 1));
        size_t n = std::min(rows.size() - start, size_t(count));
        lua_createtable(L, int(n), 0);
        for (size_t i = 0; i < n; ++i)
        {
            auto& ch = rows[start + i];
            auto& node = scene.nodes[ch.node];
            Row(L, ctx, ch.documentID, 4);
            Text(L, "name", node.name.c_str());
            Integer(L, "node", node.documentID);
            Text(L, "path",
                 ch.path == ChannelPath::Weights ? "Shape Keys"
                     : ch.path == ChannelPath::Rotation    ? "Rotation"
                     : ch.path == ChannelPath::Scale ? "Scale"
                                                     : "Position");
            auto begin = std::lower_bound(ch.keys->times.begin(), ch.keys->times.end(), lo);
            auto end = std::upper_bound(begin, ch.keys->times.end(), hi);
            lua_createtable(L, int(end - begin), 0);
            int j = 0;
            for (auto it = begin; it != end; ++it)
            {
                lua_pushnumber(L, *it);
                lua_rawseti(L, -2, ++j);
            }
            lua_setfield(L, -2, "times");
            lua_rawseti(L, -2, i + 1);
        }
        return 1;
    }

    int TimelineView::Select(lua_State* L, ScriptContext& ctx)
    {
        auto& v = *ctx.animation;
        StringView mode(luaL_checkstring(L, 2));
        if (mode == "pin")
        {
            luaL_checktype(L, 3, LUA_TBOOLEAN);
            v.pinned = lua_toboolean(L, 3);
            return 0;
        }
        if (mode == "player")
        {
            auto id = ID(L, ctx, 3);
            luaL_argcheck(L, ctx.scene.Player(id), 3, "missing Timeline player");
            v.switchPlayer = v.player != id;
            v.player = id;
            if (v.switchPlayer)
                v.pinned = true;
            v.solo = false;
            v.track = v.strip = -1;
        }
        else if (mode == "track")
        {
            v.track = ResolveTrack(L, ctx, 3);
            v.strip = -1;
        }
        else if (mode == "strip")
        {
            ResolveStrip(L, ctx, 3, v.track, v.strip);
            if (!v.live)
            {
                int clip = ctx.scene.tracks[v.track].strips[v.strip].clip;
                if (auto* p = ctx.scene.Player(v.player))
                    if (int bound = ctx.scene.BoundClip(*p, clip); bound >= 0)
                        clip = bound;
                v.resetClip = v.clip != clip;
                v.clip = clip;
            }
        }
        else if (v.live)
            return luaL_error(L, "Play owns the live sample");
        else if (mode == "source" && !ctx.scene.clips.empty())
        {
            if (!lua_isnoneornil(L, 3))
            {
                v.clip = Resolve(L, ctx.scene.clips, ID(L, ctx, 3));
                v.resetClip = true;
            }
            v.solo = true;
        }
        else if (mode == "nla")
            v.solo = false;
        else
            return luaL_error(L, "unavailable animation mode");
        v.inspect = true;
        return 0;
    }

    int TimelineView::Skeleton(lua_State* L, ScriptContext& ctx)
    {
        luaL_checktype(L, 2, LUA_TBOOLEAN);
        ctx.animation->bones = lua_toboolean(L, 2);
        return 0;
    }

    int TimelineView::Write(lua_State* L, ScriptContext& ctx)
    {
        auto& v = *ctx.animation;
        if (ctx.readOnly || v.live || v.change != Change::None)
            return luaL_error(L, "animation edit unavailable");
        StringView field(luaL_checkstring(L, 3));
        if (field == "cancel")
        {
            v.change = Change::Cancel;
            return 0;
        }
        if (field == "sequence" || field == "unique" || field == "slot" || field == "speed" || field == "autoplay" ||
            field == "loop" || field == "priority" || field == "offset")
        {
            auto* player = ctx.scene.Player(ID(L, ctx, 2));
            luaL_argcheck(L, player && player->documentID == v.player, 2, "inactive Timeline player");
            auto& p = v.settings;
            p = player->timeline;
            v.change = Change::Player;
            if (field == "sequence")
            {
                auto id = ID(L, ctx, 4);
                bool found = std::ranges::any_of(ctx.scene.components, [&](auto& c)
                                                 { return c.type == "Timeline" && c.timeline.sequence == id; }) ||
                    std::ranges::find(ctx.scene.tracks, id, &Track::sequence) != ctx.scene.tracks.end();
                luaL_argcheck(L, found, 4, "missing sequence");
                p.sequence = id;
                p.slots.clear();
                p.bindOwner = true;
                v.change = Change::Sequence;
            }
            else if (field == "unique")
                v.change = Change::Unique;
            else if (field == "slot")
            {
                auto source = ID(L, ctx, 4);
                int index = Resolve(L, ctx.scene.clips, source);
                bool used =
                    std::ranges::any_of(ctx.scene.tracks,
                                        [&](auto& t)
                                        {
                                            return t.sequence == p.sequence &&
                                                std::ranges::find(t.strips, index, &Strip::clip) != t.strips.end();
                                        });
                luaL_argcheck(L, used, 4, "missing sequence slot");
                uint64_t target = 0;
                if (!lua_isnoneornil(L, 5))
                {
                    target = ID(L, ctx, 5);
                    int dest = Resolve(L, ctx.scene.clips, target);
                    luaL_argcheck(L, ctx.scene.clips[dest].issue.empty(), 5, "unresolved clip");
                }
                std::erase_if(p.slots, [&](auto& slot) { return slot.source == source; });
                p.slots.push_back({source, target});
                v.change = Change::Slot;
            }
            else if (field == "speed")
                p.speed = std::clamp(Finite(L, 4), .001f, 100.f);
            else if (field == "offset")
                p.offset = std::max(0.f, Finite(L, 4));
            else if (field == "priority")
                p.priority = int(std::clamp(Finite(L, 4), -100000.f, 100000.f));
            else
            {
                luaL_checktype(L, 4, LUA_TBOOLEAN);
                (field == "loop" ? p.loop : p.autoplay) = lua_toboolean(L, 4);
            }
            return 0;
        }
        if (field == "add_track")
        {
            size_t length;
            auto* name = luaL_checklstring(L, 4, &length);
            luaL_argcheck(L, length && std::strlen(name) == length, 4, "expected a track name");
            v.trackName.assign(name, length);
            if (!lua_isnoneornil(L, 5))
            {
                v.data.type = luaL_checkstring(L, 5);
                luaL_argcheck(L, !v.data.type.empty(), 5, "missing track type");
                if (v.data.type != "markers")
                {
                    v.data.start = std::max(0.f, Finite(L, 6));
                    v.data.end = Finite(L, 7);
                    luaL_argcheck(L, v.data.end > v.data.start, 7, "expected a positive duration");
                    luaL_checktype(L, 8, LUA_TTABLE);
                    lua_pushnil(L);
                    while (lua_next(L, 8))
                    {
                        luaL_checktype(L, -2, LUA_TSTRING);
                        auto* key = lua_tostring(L, -2);
                        luaL_argcheck(L, *key, 8, "missing parameter name");
                        float x = Finite(L, -1);
                        v.data.parameters.push_back({key, x});
                        lua_pop(L, 1);
                    }
                    std::ranges::sort(v.data.parameters, {}, &TrackData::Parameter::name);
                }
            }
            v.change = Change::AddTrack;
            v.track = int(ctx.scene.tracks.size());
            v.strip = -1;
            v.solo = false;
            v.inspect = true;
            return 0;
        }
        if (field == "drop_clip")
        {
            v.editTrack = ResolveTrack(L, ctx, 2);
            luaL_argcheck(L, v.player && ctx.library && ctx.scene.tracks[v.editTrack].data.type.empty(), 2,
                          "invalid clip track");
            v.asset = luaL_checkstring(L, 4);
            v.part = luaL_checkstring(L, 5);
            v.root = ID(L, ctx, 6);
            Resolve(L, ctx.scene.nodes, v.root);
            v.value.start = std::max(0.f, Finite(L, 7));
            v.change = Change::Drop;
            return 0;
        }
        if (field == "add_marker" || field == "remove_marker" || field == "marker" || field == "bind_light" ||
            field == "parameter" || field == "range")
        {
            v.editTrack = ResolveTrack(L, ctx, 2);
            auto& data = v.data;
            data = ctx.scene.tracks[v.editTrack].data;
            luaL_argcheck(L, !data.type.empty(), 2, "expected a typed track");
            v.change = Change::Content;
            if (field == "bind_light")
            {
                luaL_argcheck(L, v.player && data.type != "markers", 2, "expected a player and target track");
                std::erase_if(data.bindings, [&](auto& b) { return b.player == v.player; });
                if (!lua_isnoneornil(L, 4))
                {
                    auto id = ID(L, ctx, 4);
                    Resolve(L, ctx.scene.lights, id);
                    data.bindings.push_back({v.player, id});
                }
                v.change = Change::Binding;
            }
            else if (field == "parameter")
            {
                auto* name = luaL_checkstring(L, 4);
                auto it = std::ranges::find(data.parameters, name, &TrackData::Parameter::name);
                luaL_argcheck(L, it != data.parameters.end(), 4, "unknown parameter");
                it->value = Finite(L, 5);
            }
            else if (field == "range")
            {
                data.start = Finite(L, 4);
                data.end = Finite(L, 5);
                luaL_argcheck(L, data.start >= 0 && data.end > data.start, 4, "invalid track range");
            }
            else
            {
                luaL_argcheck(L, data.type == "markers", 2, "expected a marker track");
                if (field == "add_marker")
                {
                    float time = std::max(0.f, Finite(L, 4));
                    data.markers.push_back({"Event", time});
                    v.change = Change::AddMarker;
                }
                else
                {
                    auto i = luaL_checkinteger(L, 4);
                    luaL_argcheck(L, i > 0 && size_t(i) <= data.markers.size(), 4, "missing marker");
                    if (field == "remove_marker")
                    {
                        data.markers.erase(data.markers.begin() + i - 1);
                        v.change = Change::RemoveMarker;
                    }
                    else
                    {
                        auto* name = luaL_checkstring(L, 5);
                        luaL_argcheck(L, *name, 5, "empty marker name");
                        float time = std::max(0.f, Finite(L, 6));
                        data.markers[i - 1] = {name, time};
                    }
                }
            }
            return 0;
        }
        if (field == "reorder")
        {
            int from = ResolveTrack(L, ctx, 2);
            int to = ResolveTrack(L, ctx, 4);
            if (from == to)
                return 0;
            v.change = Change::Reorder;
            v.editTrack = from;
            v.track = v.targetTrack = to;
            v.strip = -1;
            v.inspect = true;
            return 0;
        }
        if (field == "remove_track")
        {
            v.editTrack = ResolveTrack(L, ctx, 2);
            v.change = Change::RemoveTrack;
            if (v.track == v.editTrack)
                v.track = v.strip = -1;
            else if (v.track > v.editTrack)
                --v.track;
            v.inspect = true;
            return 0;
        }
        if (field == "add_strip")
        {
            int track = ResolveTrack(L, ctx, 2);
            luaL_argcheck(L, ctx.scene.tracks[track].data.type.empty(), 2, "expected a clip track");
            int clip = Resolve(L, ctx.scene.clips, ID(L, ctx, 4));
            auto const& source = ctx.scene.clips[clip];
            luaL_argcheck(L, source.issue.empty(), 4, "unresolved clip binding");
            float start = Finite(L, 5);
            float end = start + (source.end - source.start);
            luaL_argcheck(L, std::isfinite(end) && end > start, 4, "expected a playable clip");
            v.value = {.clip = clip, .start = start, .end = end, .clipStart = source.start, .clipEnd = source.end};
            v.change = Change::AddStrip;
            v.track = v.editTrack = track;
            v.strip = int(ctx.scene.tracks[track].strips.size());
            v.resetClip = v.clip != clip;
            v.clip = clip;
            v.solo = false;
            v.inspect = true;
            return 0;
        }
        if (field == "mute")
        {
            luaL_checktype(L, 4, LUA_TBOOLEAN);
            v.editTrack = ResolveTrack(L, ctx, 2);
            v.mute = lua_toboolean(L, 4);
            v.change = Change::Mute;
            return 0;
        }
        ResolveStrip(L, ctx, 2, v.editTrack, v.editStrip);
        auto s = ctx.scene.tracks[v.editTrack].strips[v.editStrip];
        if (field == "move")
        {
            s.start = Finite(L, 4);
            s.end = Finite(L, 5);
            luaL_argcheck(L, s.end >= s.start, 5, "strip ends before its start");
            int dest = lua_isnoneornil(L, 6) ? v.editTrack : ResolveTrack(L, ctx, 6);
            luaL_argcheck(L, ctx.scene.tracks[dest].data.type.empty(), 6, "expected a clip track");
            int slot = v.editStrip;
            if (dest != v.editTrack)
            {
                // New arrivals blend last. A round trip can restore the original overlap priority.
                lua_Integer last = lua_Integer(ctx.scene.tracks[dest].strips.size()) + 1;
                auto position = luaL_optinteger(L, 7, last);
                luaL_argcheck(L, position >= 1 && position <= last, 7, "invalid strip position");
                slot = int(position - 1);
            }
            v.track = v.targetTrack = dest;
            v.strip = v.targetStrip = slot;
            v.inspect = true;
        }
        else if (field == "start")
        {
            s.start = Finite(L, 4);
            s.end = std::max(s.start, s.end);
        }
        else if (field == "finish")
            s.end = std::max(s.start, Finite(L, 4));
        else if (field == "clip_start" || field == "clip_end")
        {
            if (field == "clip_start")
                s.clipStart = Finite(L, 4);
            else
                s.clipEnd = Finite(L, 4);
            s.clipEnd = std::max(s.clipStart + .0001f, s.clipEnd);
            luaL_argcheck(L, s.clipEnd > s.clipStart, 4, "invalid trim range");
        }
        else if (field == "rate")
            s.rate = std::clamp(Finite(L, 4), .001f, 100.f);
        else if (field == "influence")
            s.influence = std::clamp(Finite(L, 4), 0.f, 1.f);
        else if (field == "cyclic")
        {
            luaL_checktype(L, 4, LUA_TBOOLEAN);
            s.cyclic = lua_toboolean(L, 4);
        }
        else
            return luaL_error(L, "unknown strip field");
        v.value = s;
        v.change = field == "move" ? Change::Move : Change::Strip;
        return 0;
    }

    const char* TimelineView::Apply(SceneData& scene, uint64_t uniqueID) const
    {
        if (change == Change::Player || change == Change::Slot || change == Change::Sequence ||
            change == Change::Unique)
        {
            auto it = std::ranges::find(scene.components, player, &ScriptComponent::documentID);
            if (it == scene.components.end() || it->type != "Timeline")
                return nullptr;
            if (change == Change::Unique)
            {
                if (!uniqueID)
                    return nullptr;
                scene.MakeUnique(*it, uniqueID);
                return "Make Timeline Sequence Unique";
            }
            it->timeline = settings;
            return change == Change::Slot    ? "Bind Timeline Slot"
                : change == Change::Sequence ? "Assign Timeline Sequence"
                                             : "Edit Timeline Player";
        }
        if (change == Change::AddTrack)
        {
            auto& row = scene.tracks.emplace_back();
            row.name = trackName;
            row.data = data;
            if (auto* p = scene.Player(player))
                row.sequence = p->timeline.sequence;
            return "Add Timeline Track";
        }
        if (change == Change::Content || change == Change::AddMarker || change == Change::RemoveMarker ||
            change == Change::Binding)
        {
            scene.tracks[editTrack].data = data;
            return change == Change::Binding     ? "Bind Timeline Target"
                : change == Change::AddMarker    ? "Add Marker"
                : change == Change::RemoveMarker ? "Remove Marker"
                                                 : "Edit Timeline Track";
        }
        if (change == Change::RemoveTrack)
        {
            scene.tracks.erase(scene.tracks.begin() + editTrack);
            return "Remove Timeline Track";
        }
        if (change == Change::AddStrip)
        {
            scene.tracks[editTrack].strips.push_back(value);
            return "Add Timeline Strip";
        }
        if (change == Change::Mute)
        {
            scene.tracks[editTrack].mute = mute;
            return "Mute Track";
        }
        if (change == Change::Reorder)
        {
            auto first = scene.tracks.begin();
            if (editTrack < targetTrack)
                std::rotate(first + editTrack, first + editTrack + 1, first + targetTrack + 1);
            else
                std::rotate(first + targetTrack, first + editTrack, first + editTrack + 1);
            return "Reorder Timeline Track";
        }
        if (change == Change::Move && targetTrack != editTrack)
        {
            auto& from = scene.tracks[editTrack].strips;
            auto& to = scene.tracks[targetTrack].strips;
            from.erase(from.begin() + editStrip);
            to.insert(to.begin() + targetStrip, value);
            return "Move Timeline Strip";
        }
        if (change == Change::Strip || change == Change::Move)
        {
            scene.tracks[editTrack].strips[editStrip] = value;
            return change == Change::Move ? "Move Timeline Strip" : "Edit Timeline Strip";
        }
        return nullptr;
    }
} // namespace Editor
