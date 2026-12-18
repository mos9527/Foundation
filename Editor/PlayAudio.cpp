#include <cmath>
#include "PlaySession.hpp"

namespace Editor
{
    void AudioWorld::Open()
    {
        if (attempted)
            return;
        attempted = true;
        initialized = SDL_InitSubSystem(SDL_INIT_AUDIO);
        if (initialized)
            device = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, nullptr);
        if (!device)
            SDL_Log("Play audio unavailable: %s", SDL_GetError());
        else if (suspended)
            SDL_PauseAudioDevice(device);
    }

    AudioWorld::~AudioWorld()
    {
        shots.clear();
        players.clear();
        if (device)
            SDL_CloseAudioDevice(device);
        if (initialized)
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }

    void SDLCALL AudioWorld::Voice::Fill(void* user, SDL_AudioStream* stream, int additional, int)
    {
        auto& voice = *static_cast<Voice*>(user);
        auto& wave = *voice.clip;
        while (additional > 0 && !voice.finished)
        {
            int count = std::min(additional, wave.size - voice.cursor);
            if (!SDL_PutAudioStreamData(stream, wave.pcm.get() + voice.cursor, count))
            {
                voice.finished = true;
                break;
            }
            additional -= count;
            voice.cursor += count;
            if (voice.cursor == wave.size)
            {
                voice.cursor = 0;
                if (!voice.loop)
                {
                    SDL_FlushAudioStream(stream);
                    voice.finished = true;
                }
            }
        }
    }

    bool AudioWorld::Add(ScriptComponent const& c, ProjectLibrary const* library, String& error, bool preview)
    {
        AudioSettings settings;
        if (Contains(c.owner) || !settings.Read(c))
        {
            error = Format("Invalid or duplicate Audio Player on node #{}.", c.owner);
            return false;
        }
        auto& player = players[c.owner];
        player.volume = settings.volume;
        player.pitch = settings.pitch;
        player.loop = settings.loop;
        if (settings.clip.empty() && c.audioBytes.empty())
            return true;
        String name = c.audioName;
        AssetBytes source;
        Span<const uint8_t> bytes = c.audioBytes;
        String key = settings.clip;
        if (key.empty())
        {
            char uuid[40];
            key = Format("embedded:{}", FUUID::FromBytes(bytes.data(), bytes.size()).Format(uuid, sizeof(uuid)));
        }
        auto& wave = clips[key];
        if (!wave)
        {
            if (!settings.clip.empty())
            {
                if (!library)
                {
                    error = Format("Missing project for Audio Player clip '{}'.", key);
                    return false;
                }
                if (!library->ReadAudio(key, name, source, error))
                    return false;
                bytes = source;
            }
            auto decoded = ConstructShared<Wave>(GLOBAL_ALLOC);
            if (!decoded->Decode(bytes, name, error))
                return false;
            wave = std::move(decoded);
        }
        player.clip = wave;
        if (settings.autoplay || preview)
            Play(c.owner);
        return true;
    }

    bool AudioWorld::Playing(uint64_t owner) const
    {
        auto it = players.find(owner);
        return it != players.end() && it->second.primary && !it->second.paused && !it->second.primary->Done();
    }

    void AudioWorld::Play(uint64_t owner, bool oneShot)
    {
        auto& p = players.at(owner);
        if (!p.clip)
            return;
        Open();
        if (!device)
            return;
        if (oneShot)
        {
            std::erase_if(shots, [](auto& v) { return v->Done(); });
            if (shots.size() >= 32)
                shots.erase(shots.begin());
        }
        else
            Stop(owner);
        auto v = ConstructUnique<Voice>(GLOBAL_ALLOC);
        v->clip = p.clip;
        v->loop = !oneShot && p.loop;
        v->stream.reset(SDL_CreateAudioStream(&p.clip->spec, nullptr));
        auto* s = v->stream.get();
        if (!s || !SDL_SetAudioStreamGain(s, p.volume) || !SDL_SetAudioStreamFrequencyRatio(s, p.pitch) ||
            !SDL_SetAudioStreamGetCallback(s, Voice::Fill, v.get()) || !SDL_BindAudioStream(device, s))
        {
            SDL_Log("Cannot play WAV: %s", SDL_GetError());
            return;
        }
        if (oneShot)
            shots.push_back(std::move(v));
        else
            p.primary = std::move(v);
    }

    void AudioWorld::Pause(uint64_t owner, bool pause)
    {
        auto& p = players.at(owner);
        if (!p.primary || p.paused == pause)
            return;
        if (pause)
            SDL_UnbindAudioStream(p.primary->stream.get());
        else if (!SDL_BindAudioStream(device, p.primary->stream.get()))
            return;
        p.paused = pause;
    }

    void AudioWorld::Stop(uint64_t owner)
    {
        auto& p = players.at(owner);
        p.primary.reset();
        p.paused = false;
    }

    void AudioWorld::Volume(uint64_t owner, float gain)
    {
        auto& p = players.at(owner);
        p.volume = gain;
        if (p.primary)
            SDL_SetAudioStreamGain(p.primary->stream.get(), gain);
    }

    void AudioWorld::Pitch(uint64_t owner, float ratio)
    {
        auto& p = players.at(owner);
        p.pitch = ratio;
        if (p.primary)
            SDL_SetAudioStreamFrequencyRatio(p.primary->stream.get(), ratio);
    }

    void AudioWorld::Loop(uint64_t owner, bool loop)
    {
        auto& p = players.at(owner);
        p.loop = loop;
        if (p.primary)
            p.primary->loop = loop;
    }

    void AudioWorld::Update(bool pause)
    {
        if (suspended != pause)
        {
            suspended = pause;
            if (device)
            {
                if (pause)
                    SDL_PauseAudioDevice(device);
                else
                    SDL_ResumeAudioDevice(device);
            }
        }
        std::erase_if(shots, [](auto& v) { return v->Done(); });
        for (auto& [id, p] : players)
            if (p.primary && p.primary->Done())
                Stop(id);
    }

    static constexpr char audioType[] = "Foundation.Play.AudioPlayer";
    void PlaySession::InstallAudio(lua_State* L)
    {
        luaL_newmetatable(L, audioType);
        lua_newtable(L);
        for (auto method :
             {"play", "pause", "resume", "stop", "is_playing", "play_one_shot", "set_volume", "set_pitch", "set_loop"})
        {
            lua_pushvalue(L, 1);
            lua_pushstring(L, method);
            lua_pushcclosure(L, ControlAudio, 2);
            lua_setfield(L, -2, method);
        }
        lua_setfield(L, -2, "__index");
        lua_pushstring(L, audioType);
        lua_setfield(L, -2, "__metatable");
        lua_pop(L, 1);
    }

    int PlaySession::NodeAudio(lua_State* L)
    {
        auto id = uint64_t(luaL_checkinteger(L, 1));
        if (!Host(L).audio.Contains(id))
        {
            lua_pushnil(L);
            lua_pushliteral(L, "Node has no Audio Player");
            return 2;
        }
        *static_cast<uint64_t*>(lua_newuserdatauv(L, sizeof(id), 0)) = id;
        luaL_setmetatable(L, audioType);
        return 1;
    }

    int PlaySession::ControlAudio(lua_State* L)
    {
        auto& audio = Host(L).audio;
        auto id = *static_cast<uint64_t*>(luaL_checkudata(L, 1, audioType));
        if (!audio.Contains(id))
            return luaL_error(L, "Expired Audio Player");
        StringView method(lua_tostring(L, lua_upvalueindex(2)));
        if (method == "is_playing")
        {
            lua_pushboolean(L, audio.Playing(id));
            return 1;
        }
        Host(L).RequireUpdate(L);
        if (method == "play" || method == "play_one_shot")
            audio.Play(id, method == "play_one_shot");
        else if (method == "stop")
            audio.Stop(id);
        else if (method == "pause" || method == "resume")
            audio.Pause(id, method == "pause");
        else if (method == "set_loop")
        {
            luaL_checktype(L, 2, LUA_TBOOLEAN);
            audio.Loop(id, lua_toboolean(L, 2));
        }
        else
        {
            auto n = luaL_checknumber(L, 2);
            if (method == "set_volume")
            {
                if (!(n >= 0 && n <= 1))
                    return luaL_error(L, "Volume must be between 0 and 1");
                audio.Volume(id, float(n));
            }
            else
            {
                if (!(n >= .25 && n <= 4))
                    return luaL_error(L, "Pitch must be between 0.25 and 4");
                audio.Pitch(id, float(n));
            }
        }
        return 0;
    }
} // namespace Editor
