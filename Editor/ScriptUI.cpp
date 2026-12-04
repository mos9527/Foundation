#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    void Workspace::LoadScript(const char* entry)
    {
        std::string diagnostic;
        if (ScriptPackage::Load(scripts, entry, diagnostic))
        {
            if (consolePackage != scripts->Entry())
                consolePackage.clear();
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
            ApplyScriptResult(ctx, root);
    }

    void Workspace::ApplyScriptResult(const ScriptContext& ctx, int root)
    {
        if (ctx.transport)
            ApplyTransport(*ctx.transport);
        if (root >= 0)
            SelectNode(root, false);
    }

    void Workspace::DrawConsoleScope(float height)
    {
        bool usePackage = scripts && consolePackage == scripts->Entry();
        const char* preview = usePackage ? scripts->ScopeName().c_str() : "Anonymous";
        float width = std::min(UI::Pixels(150), ImGui::GetContentRegionAvail().x * .32f);
        ImGui::SetNextItemWidth(std::max(1.f, width));
        ImGui::PushStyleVarY(ImGuiStyleVar_FramePadding, (height - ImGui::GetFontSize()) * .5f);
        bool open = ImGui::BeginCombo("##Lua scope", preview);
        ImGui::PopStyleVar();
        if (open)
        {
            if (ImGui::Selectable("Anonymous (default)", !usePackage))
                consolePackage.clear();
            if (!usePackage)
                ImGui::SetItemDefaultFocus();
            if (scripts)
            {
                ImGui::PushID("package");
                if (ImGui::Selectable(scripts->ScopeName().c_str(), usePackage))
                    consolePackage = scripts->Entry();
                ImGui::SetItemTooltip("%s", scripts->Entry().c_str());
                if (usePackage)
                    ImGui::SetItemDefaultFocus();
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("Lua evaluation scope");
    }

    void Workspace::DrawConsole()
    {
        const auto& style = ImGui::GetStyle();
        float height = ImGui::GetTextLineHeight() * 2 + style.FramePadding.y * 2;
        console.Draw(height + style.ItemSpacing.y);
        DrawConsoleScope(height);
        ImGui::SameLine();
        float buttonWidth = ImGui::CalcTextSize("Run Lua").x + style.FramePadding.x * 2;
        float width = std::max(1.f, ImGui::GetContentRegionAvail().x - buttonWidth - style.ItemSpacing.x);
        bool available = !editFields && DocumentReady();
        ImGui::BeginDisabled(!available);
        if (focusConsoleInput)
        {
            ImGui::SetKeyboardFocusHere();
            focusConsoleInput = false;
        }
        bool submit =
            ImGui::InputTextMultiline("##Lua input", &consoleInput, {width, height},
                                      ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CtrlEnterForNewLine);
        ImGui::SetItemTooltip("Enter to run Lua. Shift+Enter for a new line.");
        ImGui::SameLine();
        submit |= ImGui::Button("Run Lua", {buttonWidth, height});
        ImGui::EndDisabled();
        if (!available || !submit)
            return;
        focusConsoleInput = true;
        if (consoleInput.find_first_not_of(" \t\r\n") == std::string::npos)
            return;
        std::string diagnostic;
        ScriptPackage* scope = scripts.get();
        if (!scope || consolePackage.empty())
        {
            if (!anonymousConsole && !ScriptPackage::Load(anonymousConsole, nullptr, diagnostic))
            {
                LOG(Editor, LogError, "Could not start anonymous Lua scope: {}", diagnostic);
                return;
            }
            scope = anonymousConsole.get();
        }
        LOG(Editor, LogInfo, "[Lua {}] > {}", scope->ScopeName(), consoleInput);
        auto ctx = ScriptState();
        int root;
        if (scope->Evaluate(consoleInput, ctx, history, diagnostic, &root))
        {
            ApplyScriptResult(ctx, root);
            consoleInput.clear();
        }
        else
        {
            LOG(Editor, LogError, "{}", diagnostic);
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
