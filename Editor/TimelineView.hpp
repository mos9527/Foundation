#pragma once
#include <lua.hpp>
#include "Scene.hpp"

namespace Editor
{
    struct ScriptContext;
    enum class PanelMount
    {
        Window,
        Timeline,
        AnimationProperties
    };

    // A callback gets a copy of workspace state. Edits reach the document only after it returns successfully.
    struct TimelineView
    {
        int clip{}, track{-1}, strip{-1};
        bool solo{}, live{}, paused{}, bones{}, inspect{}, resetClip{};
        float time{};
        const char* filter{""};
        uint64_t player{};
        bool pinned{}, switchPlayer{};
        const char* status{""};
        TimelineSettings settings;
        enum class Change
        {
            None,
            Player,
            Sequence,
            Unique,
            Slot,
            AddTrack,
            RemoveTrack,
            AddStrip,
            Content,
            AddMarker,
            RemoveMarker,
            Binding,
            Drop,
            Mute,
            Strip,
            Move,
            Reorder,
            Cancel
        } change{};
        int editTrack{-1}, editStrip{-1};
        int targetTrack{-1}, targetStrip{-1};
        String trackName, asset, part;
        uint64_t root{};
        TrackData data;
        Asset::Strip value{};
        bool mute{};

        static int Snapshot(lua_State*, ScriptContext&);
        static int Roots(lua_State*, ScriptContext&);
        static int Channels(lua_State*, ScriptContext&);
        static int Select(lua_State*, ScriptContext&);
        static int Write(lua_State*, ScriptContext&);
        static int Skeleton(lua_State*, ScriptContext&);
        bool Structural() const
        {
            return change == Change::AddMarker || change == Change::RemoveMarker || change == Change::Binding ||
                change == Change::Sequence || change == Change::Unique || change == Change::Slot ||
                change == Change::AddTrack || change == Change::RemoveTrack || change == Change::AddStrip;
        }
        const char* Apply(SceneData& scene, uint64_t uniqueID = 0) const;
    };
} // namespace Editor
