#pragma once
#include <SDL3/SDL.h>
#include "ProjectLibrary.hpp"

namespace Editor
{
    struct Wave
    {
        SDL_AudioSpec spec{};
        std::unique_ptr<Uint8, decltype(&SDL_free)> pcm{nullptr, SDL_free};
        int size{};
        bool Decode(Span<const uint8_t> bytes, String const& name, String& error);
    };

    struct AudioSettings
    {
        String clip;
        float volume{1}, pitch{1};
        bool loop{}, autoplay{};
        bool Read(ScriptComponent const& c);
    };

    ScriptComponent AudioComponent();
    ScriptField* AudioClipField(ScriptComponent& c);
    bool EmbedAudio(ScriptComponent& c, ProjectLibrary const* library, String& error);
} // namespace Editor
