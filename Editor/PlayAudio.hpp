#pragma once
#include <atomic>
#include <map>
#include "Wave.hpp"

namespace Editor
{
    class AudioWorld
    {
        struct Voice
        {
            std::shared_ptr<const Wave> clip;
            int cursor{}; // Only touched by the SDL stream callback.
            std::atomic_bool loop{}, finished{};
            std::unique_ptr<SDL_AudioStream, decltype(&SDL_DestroyAudioStream)> stream{nullptr, SDL_DestroyAudioStream};
            static void SDLCALL Fill(void* user, SDL_AudioStream* stream, int additional, int total);
            bool Done() const { return finished && SDL_GetAudioStreamAvailable(stream.get()) <= 0; }
        };
        struct Player
        {
            std::shared_ptr<const Wave> clip;
            float volume{1}, pitch{1};
            bool loop{}, paused{};
            std::unique_ptr<Voice> primary;
        };
        std::map<uint64_t, Player> players;
        std::vector<std::unique_ptr<Voice>> shots;
        std::map<String, std::shared_ptr<Wave>> clips;
        SDL_AudioDeviceID device{};
        bool initialized{}, attempted{}, suspended{};
        void Open();

    public:
        ~AudioWorld();
        bool Add(ScriptComponent const& c, ProjectLibrary const* library, String& error, bool preview = false);
        bool Contains(uint64_t owner) const { return players.contains(owner); }
        bool Playing(uint64_t owner) const;
        void Play(uint64_t owner, bool oneShot = false);
        void Pause(uint64_t owner, bool pause);
        void Stop(uint64_t owner);
        void Volume(uint64_t owner, float gain);
        void Pitch(uint64_t owner, float ratio);
        void Loop(uint64_t owner, bool loop);
        void Update(bool pause);
    };
} // namespace Editor
