#pragma once
#include <atomic>
#include "Wave.hpp"

namespace Editor
{
    class AudioWorld
    {
        struct Voice
        {
            SharedPtr<const Wave> clip;
            int cursor{}; // Only touched by the SDL stream callback.
            std::atomic_bool loop{}, finished{};
            UniquePtr<SDL_AudioStream, decltype(&SDL_DestroyAudioStream)> stream{nullptr, SDL_DestroyAudioStream};
            static void SDLCALL Fill(void* user, SDL_AudioStream* stream, int additional, int total);
            bool Done() const { return finished && SDL_GetAudioStreamAvailable(stream.get()) <= 0; }
        };
        struct Player
        {
            SharedPtr<const Wave> clip;
            float volume{1}, pitch{1};
            bool loop{}, paused{};
            UniquePtr<Voice> primary;
        };
        Map<uint64_t, Player> players{GLOBAL_ALLOC};
        Vector<UniquePtr<Voice>> shots{GLOBAL_ALLOC};
        Map<String, SharedPtr<Wave>> clips{GLOBAL_ALLOC};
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
