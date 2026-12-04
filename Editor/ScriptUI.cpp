#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    void Workspace::LoadScript(const char* entry)
    {
        std::string diagnostic;
        if (ScriptPackage::Load(scripts, entry, diagnostic))
        {
            LOG(Editor, LogInfo, "Loaded Lua package {}", scripts->Entry());
        }
        else
        {
            LOG(Editor, LogError, "Could not load Lua package {}: {}", entry, diagnostic);
            error = diagnostic.c_str();
        }
    }

    bool Workspace::CanRunScript() const { return scripts && !editFields && DocumentReady(); }

    ScriptContext Workspace::ScriptState() const
    {
        ScriptContext ctx{*scene, documentGeneration, selected};
        if (!still && !scene->clips.empty())
        {
            auto state = PreviewTransport();
            if (state.end > state.begin)
                ctx.transport = state;
        }
        return ctx;
    }

    void Workspace::RunScript(size_t command)
    {
        if (!CanRunScript())
            return;
        std::string diagnostic;
        int root;
        auto ctx = ScriptState();
        if (!scripts->Run(command, ctx, history, diagnostic, &root))
        {
            LOG(Editor, LogError, "{}", diagnostic);
            error = diagnostic.c_str();
        }
        else
        {
            if (ctx.transport)
                ApplyTransport(*ctx.transport);
            if (root >= 0)
                SelectNode(root, false);
        }
    }

    int Workspace::DrawScriptItems(std::span<const PanelItem> items)
    {
        int clicked = -1;
        for (size_t i = 0; i < items.size(); ++i)
        {
            const auto& item = items[i];
            if (item.power.id)
            {
                if (auto* light = item.power.Resolve(*scene, documentGeneration))
                {
                    auto key = Format("{}/{}", item.power.id, item.text);
                    ImGui::PushID(key.c_str());
                    if (UI::LightPower(item.text.c_str(), light->light.power))
                        Edited(Format("Set {}", item.text).c_str(), Fields(Section::Lights));
                    ImGui::PopID();
                }
            }
            else if (item.command >= 0)
            {
                auto& command = scripts->Commands()[item.command];
                ImGui::PushID(int(i));
                ImGui::BeginDisabled(!CanRunScript());
                if (ImGui::Button(command.title.c_str()))
                    clicked = item.command;
                ImGui::EndDisabled();
                ImGui::PopID();
            }
            else
                ImGui::TextUnformatted(item.text.data(), item.text.data() + item.text.size());
        }
        return clicked;
    }

    void Workspace::DrawScriptPanels()
    {
        if (!scripts)
            return;
        std::vector<PanelItem> items;
        auto panels = scripts->Panels();
        for (size_t i = 0; i < panels.size(); ++i)
        {
            auto& panel = panels[i];
            if (!panel.open)
                continue;
            auto title = Format("{}###LuaPanel/{}/{}", panel.title, scripts->Entry(), panel.id);
            ImGui::SetNextWindowSize({UI::Pixels(280), UI::Pixels(150)}, ImGuiCond_FirstUseEver);
            int clicked = -1;
            if (ImGui::Begin(title.c_str(), &panel.open))
            {
                std::string diagnostic;
                if (!scripts->Describe(i, ScriptState(), items, diagnostic))
                {
                    panel.open = false;
                    LOG(Editor, LogError, "{}", diagnostic);
                    error = diagnostic.c_str();
                }
                clicked = DrawScriptItems(items);
            }
            ImGui::End();
            if (clicked >= 0)
                RunScript(size_t(clicked));
        }
    }
} // namespace Editor
