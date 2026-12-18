#pragma once
#include <imgui_internal.h>
#include "PlaySession.hpp"

namespace Editor
{
    // Resolve names once, keeping device and ImGui state outside the fixed-tick simulation.
    struct PlayInput
    {
        Vector<ImGuiKey> buttons{GLOBAL_ALLOC};
        ImGuiKey negative{}, positive{}, low{}, high{};

        bool Resolve(PlaySession::Action const& action, String& error)
        {
            auto resolve = [&](String const& name, ImGuiKey& result)
            {
                if (name.empty())
                    return true;
                for (int key = ImGuiKey_Tab; key <= ImGuiKey_GamepadRStickDown; ++key)
                    if (name == ImGui::GetKeyName(ImGuiKey(key)))
                    {
                        result = ImGuiKey(key);
                        return true;
                    }
                error = Format("Unknown Play key '{}' for action '{}'.", name, action.name);
                return false;
            };
            for (auto& name : action.buttons)
                if (!resolve(name, buttons.emplace_back()))
                    return false;
            if (!resolve(action.negative, negative) || !resolve(action.positive, positive))
                return false;
            if (action.axis.empty())
                return true;
            struct Axis
            {
                const char* name;
                ImGuiKey low, high;
            };
            static constexpr Axis axes[] = {
                {"GamepadLeftX", ImGuiKey_GamepadLStickLeft, ImGuiKey_GamepadLStickRight},
                {"GamepadLeftY", ImGuiKey_GamepadLStickUp, ImGuiKey_GamepadLStickDown},
                {"GamepadRightX", ImGuiKey_GamepadRStickLeft, ImGuiKey_GamepadRStickRight},
                {"GamepadRightY", ImGuiKey_GamepadRStickUp, ImGuiKey_GamepadRStickDown},
                {"GamepadL2", ImGuiKey_None, ImGuiKey_GamepadL2},
                {"GamepadR2", ImGuiKey_None, ImGuiKey_GamepadR2},
            };
            for (auto& a : axes)
                if (action.axis == a.name)
                {
                    low = a.low;
                    high = a.high;
                    return true;
                }
            error = Format("Unknown Play axis '{}' for '{}'.", action.axis, action.name);
            return false;
        }

        void Sample(PlaySession& session, size_t i) const
        {
            auto available = [](ImGuiKey key)
            {
                return key != ImGuiKey_None &&
                    (key < ImGuiKey_GamepadStart || (ImGui::GetIO().BackendFlags & ImGuiBackendFlags_HasGamepad));
            };
            auto held = [&](ImGuiKey key) { return available(key) && ImGui::IsKeyDown(key); };
            if (!buttons.empty())
            {
                bool down = false, pressed = false;
                for (auto key : buttons)
                {
                    down |= held(key);
                    pressed |= available(key) && ImGui::IsKeyPressed(key, false);
                }
                session.SetInput(i, down, pressed && !session.Actions()[i].down);
                return;
            }
            auto amount = [&](ImGuiKey key) { return available(key) ? ImGui::GetKeyData(key)->AnalogValue : 0.f; };
            float digital = float(held(positive)) - float(held(negative));
            session.SetAxis(i, digital != 0 ? digital : amount(high) - amount(low));
        }
    };
} // namespace Editor
