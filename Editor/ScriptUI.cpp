#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    namespace
    {
        template <class Visit>
        void BindingTargets(const SceneData& scene, ScriptFieldType type, Visit visit)
        {
            switch (type)
            {
            case ScriptFieldType::Node:
                for (int i : scene.order)
                    visit(scene.nodes[i].documentID, scene.nodes[i].name);
                break;
            case ScriptFieldType::Light:
                for (auto& l : scene.lights)
                    visit(l.documentID, scene.nodes[l.node].name);
                break;
            case ScriptFieldType::Mesh:
                for (auto& m : scene.meshes)
                    visit(m.documentID, scene.nodes[m.node].name);
                break;
            case ScriptFieldType::Clip:
                for (auto& clip : scene.clips)
                    visit(clip.documentID, clip.name);
                break;
            default:
                break;
            }
        }
        bool DrawField(const SceneData& scene, ScriptField& field)
        {
            switch (field.type)
            {
            case ScriptFieldType::Boolean:
                return ImGui::Checkbox("##value", &field.boolean);
            case ScriptFieldType::Number:
                {
                    double n = field.number;
                    if (!ImGui::DragScalar("##value", ImGuiDataType_Double, &n, .05f) || !std::isfinite(n))
                        return false;
                    field.number = n;
                    return true;
                }
            case ScriptFieldType::String:
                {
                    std::string text(field.text.data(), field.text.size());
                    if (!ImGui::InputText("##value", &text))
                        return false;
                    field.text.assign(text.data(), text.size());
                    return true;
                }
            default:
                {
                    auto selected = field.target;
                    String preview =
                        selected ? Format("Missing {} #{}", scriptFieldTypes[size_t(field.type)], selected) : "Unbound";
                    auto label = [](uint64_t id, const String& name) { return Format("{} (#{})", name, id); };
                    if (selected)
                        BindingTargets(scene, field.type,
                                       [&](uint64_t id, const String& name)
                                       {
                                           if (id == selected)
                                               preview = label(id, name);
                                       });
                    if (ImGui::BeginCombo("##binding", preview.c_str()))
                    {
                        if (ImGui::Selectable("Unbound", !selected))
                            field.target = 0;
                        BindingTargets(scene, field.type,
                                       [&](uint64_t id, const String& name)
                                       {
                                           if (ImGui::Selectable(label(id, name).c_str(), id == selected))
                                               field.target = id;
                                       });
                        ImGui::EndCombo();
                    }
                    return selected != field.target;
                }
            }
        }
        bool DrawLightGroup(const PanelItem& item, SceneData& scene, uint64_t generation)
        {
            const auto& group = *item.lightGroup;
            auto current = group.Read(scene, generation);
            if (!current.available)
                return false;
            UI::Property(item.text.c_str());
            if (group.property == ScriptLightGroup::Type)
            {
                bool changed = false;
                if (ImGui::BeginCombo("##type", current.mixed ? "Mixed" : lightNames[int(current.first)]))
                {
                    for (uint32_t type = kGSLightTypeDirectional; type <= kGSLightTypeRect; ++type)
                        if (ImGui::Selectable(lightNames[type], !current.mixed && current.first == type))
                            changed = group.Set(scene, generation, float(type));
                    ImGui::EndCombo();
                }
                return changed;
            }
            if (group.property == ScriptLightGroup::IntensityScale)
            {
                if (ImGui::DragFloat("##scale", &current.first, .01f, 0.f, FLT_MAX,
                                     current.mixed ? "%.2fx (mixed)" : "%.2fx", ImGuiSliderFlags_AlwaysClamp))
                    return group.Set(scene, generation, current.first);
                return false;
            }
            float width = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemInnerSpacing.x) * .5f;
            bool changed = false;
            for (int axis = 0; axis < 2; ++axis)
            {
                if (axis)
                {
                    ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
                    current = group.Read(scene, generation, axis);
                }
                ImGui::SetNextItemWidth(width);
                if (ImGui::DragFloat(axis ? "##y" : "##x", &current.first, .01f, .001f, FLT_MAX,
                                     current.mixed ? "%.3f (mixed)" : "%.3f", ImGuiSliderFlags_AlwaysClamp))
                    changed |= group.Set(scene, generation, current.first, axis);
                ImGui::SetItemTooltip("%s", axis ? "Half height (disk Y radius)" : "Half width (disk X radius)");
            }
            return changed;
        }
    } // namespace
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
        ScriptContext ctx{*scene, documentGeneration, selection.PrimaryNode()};
        ctx.readOnly = bool(game);
        if (!game && !still && !scene->clips.empty())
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
            SelectNode(root);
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
        bool available = !editFields && (game || DocumentReady());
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
            else if (item.component)
            {
                auto c = std::ranges::find(scene->components, item.component, &ScriptComponent::documentID);
                if (c == scene->components.end())
                    continue;
                auto field = std::ranges::find(c->fields, item.field, &ScriptField::name);
                if (field == c->fields.end())
                    continue;
                ImGui::PushID(Format("{}/{}/{}", item.component, item.field, i).c_str());
                UI::Property(item.text.c_str());
                if (DrawField(*scene, *field))
                    Edited(Format("Set {}", item.text).c_str(), Fields(Section::Components));
                ImGui::PopID();
            }
            else if (item.lightGroup)
            {
                ImGui::PushID(item.text.c_str());
                ImGui::BeginDisabled(suppressDrag);
                if (DrawLightGroup(item, *scene, documentGeneration))
                    Edited(Format("Set {}", item.text).c_str(), Fields(Section::Lights));
                ImGui::EndDisabled();
                ImGui::PopID();
            }
            else if (item.distance)
            {
                const auto& slider = *item.distance;
                ImGui::PushID(Format("{}/{}", slider.pivotID, item.text).c_str());
                UI::Property(item.text.c_str());
                float distance = slider.distance;
                ImGui::BeginDisabled(slider.disabled || suppressDrag);
                bool changed = ImGui::SliderFloat("##distance", &distance, slider.minimum, slider.maximum, "%.2f",
                    ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoRoundToFormat);
                auto id = ImGui::GetItemID();
                if (ImGui::IsItemActivated())
                {
                    distanceDrag = slider;
                    distanceDragID = id;
                }
                const auto& gesture = distanceDrag && distanceDragID == id ? *distanceDrag : slider;
                if (changed && gesture.Apply(*scene, distance))
                    Edited(Format("Set {}", item.text).c_str(), Fields(Section::Nodes));
                if (distanceDragID == id && !ImGui::IsItemActive())
                    distanceDrag.reset();
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("%s", slider.disabled ? slider.disabled :
                        "World distance from the pivot to the farthest target. All targets move proportionally.");
                ImGui::PopID();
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
                ImGui::BeginDisabled(bool(game));
                clicked = DrawScriptItems(items);
                ImGui::EndDisabled();
            }
            ImGui::End();
            if (clicked >= 0)
                RunScript(size_t(clicked));
        }
    }
} // namespace Editor
