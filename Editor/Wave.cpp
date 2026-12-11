#include "Wave.hpp"

namespace Editor
{
    bool Wave::Decode(Span<const uint8_t> bytes, String const& name, String& error)
    {
        Uint8* data = nullptr;
        Uint32 length = 0;
        auto* io = bytes.empty() ? nullptr : SDL_IOFromConstMem(bytes.data(), bytes.size());
        if (!io || !SDL_LoadWAV_IO(io, true, &spec, &data, &length))
        {
            error = Format("Cannot decode WAV '{}': {}", name, io ? SDL_GetError() : "empty or unreadable file");
            return false;
        }
        pcm.reset(data);
        if (!length || length > INT_MAX || spec.channels < 1 || spec.channels > 8 || spec.freq <= 0 ||
            !SDL_AUDIO_FRAMESIZE(spec) || length % SDL_AUDIO_FRAMESIZE(spec))
        {
            error = Format("Invalid or unsupported WAV '{}'.", name);
            return false;
        }
        size = int(length);
        return true;
    }

    bool AudioSettings::Read(ScriptComponent const& c)
    {
        auto field = [&](const char* name, ScriptFieldType type) -> ScriptField const*
        {
            auto it = std::ranges::find(c.fields, name, &ScriptField::name);
            return it != c.fields.end() && it->type == type ? &*it : nullptr;
        };
        auto asset = field("clip", ScriptFieldType::String);
        auto gain = field("volume", ScriptFieldType::Number);
        auto ratio = field("pitch", ScriptFieldType::Number);
        auto repeat = field("loop", ScriptFieldType::Boolean);
        auto start = field("play_on_start", ScriptFieldType::Boolean);
        if (!asset || !gain || !ratio || !repeat || !start || !(gain->number >= 0 && gain->number <= 1) ||
            !(ratio->number >= .25 && ratio->number <= 4) || (!asset->text.empty() && !c.audioBytes.empty()) ||
            c.audioBytes.empty() != c.audioName.empty() || c.audioName.find('\0') != String::npos)
            return false;
        clip = asset->text;
        volume = float(gain->number);
        pitch = float(ratio->number);
        loop = repeat->boolean;
        autoplay = start->boolean;
        return true;
    }

    ScriptComponent AudioComponent()
    {
        ScriptComponent c{.type = "AudioPlayer"};
        c.fields = {{.name = "clip", .type = ScriptFieldType::String},
                    {.name = "volume", .type = ScriptFieldType::Number, .number = 1},
                    {.name = "pitch", .type = ScriptFieldType::Number, .number = 1},
                    {.name = "loop", .type = ScriptFieldType::Boolean},
                    {.name = "play_on_start", .type = ScriptFieldType::Boolean}};
        return c;
    }

    ScriptField* AudioClipField(ScriptComponent& c)
    {
        auto f = std::ranges::find(c.fields, "clip", &ScriptField::name);
        return f != c.fields.end() && f->type == ScriptFieldType::String ? &*f : nullptr;
    }

    bool EmbedAudio(ScriptComponent& c, ProjectLibrary const* library, String& error)
    {
        auto* clip = AudioClipField(c);
        if (!clip || (!clip->text.empty() && !library))
        {
            error = Format("Cannot resolve Audio Player clip on node #{}.", c.owner);
            return false;
        }
        if (!clip->text.empty())
        {
            AssetBytes source;
            if (!library->ReadAudio(clip->text, c.audioName, source, error))
                return false;
            c.audioBytes.assign(source.begin(), source.end());
            clip->text.clear();
        }
        return c.audioBytes.empty() || Wave{}.Decode(c.audioBytes, c.audioName, error);
    }
} // namespace Editor
