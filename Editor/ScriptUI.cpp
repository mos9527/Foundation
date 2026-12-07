#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>
#include <set>
#include "Behaviour.hpp"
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
                    visit(clip.documentID, clip.targetRoot ? Format("{} / #{}{}", clip.name, clip.targetRoot,
                        clip.issue.empty() ? "" : " (missing)") : clip.name);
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
        bool DrawComponentField(Workspace& workspace, ScriptComponent& component, ScriptField& field)
        {
            auto& scene = *workspace.scene;
            auto& error = workspace.error;
            if (field.type == ScriptFieldType::Node)
            {
                auto target =
                    workspace.objectPicker.Draw(workspace.ScriptState(), "##binding", field.target, "Unbound");
                if (target == field.target)
                    return false;
                if (component.type == "Armature")
                    return scene.BindArmature(component, target, error);
                field.target = target;
                return true;
            }
            if (component.type == "Animator" && field.type == ScriptFieldType::Clip)
            {
                auto choice = field;
                if (!DrawField(scene, choice))
                    return false;
                if (choice.target)
                {
                    auto source = std::ranges::find(scene.clips, choice.target, &Clip::documentID);
                    int index = scene.AnimatorClip(component.owner, int(source - scene.clips.begin()));
                    if (index < 0)
                    {
                        error = "Bind this take to the Animator's hierarchy in Assets first.";
                        return false;
                    }
                    choice.target = scene.clips[index].documentID;
                }
                field.target = choice.target;
                return true;
            }
            return DrawField(scene, field);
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
    void Workspace::LoadScript(std::string entry, PackageID id)
    {
        if (scriptGesture || distanceDrag)
        {
            suppressDrag = ImGui::IsMouseDown(ImGuiMouseButton_Left);
            ImGui::ClearActiveID();
            distanceDrag.reset();
            CancelEdit();
        }
        std::string diagnostic;
        for (auto& [key, package] : scripts.Packages())
            for (auto& panel : package->Panels())
                if (panel.immediate)
                    panel.ui.Cancel();
        auto* previous = consolePackage ? scripts.Find(*consolePackage) : nullptr;
        auto oldEntry = previous ? previous->Entry() : std::string{};
        if (scripts.Load(id, entry.c_str(), diagnostic))
        {
            objectPicker.Cancel();
            if (consolePackage && scripts.Find(*consolePackage)->Entry() != oldEntry)
                consolePackage.reset();
            dirty = true;
            LOG(Editor, LogInfo, "Loaded Lua package {}", entry);
        }
        else
        {
            LOG(Editor, LogError, "Could not load Lua package {}: {}", entry, diagnostic);
            error = diagnostic.c_str();
        }
    }

    void Workspace::DrawAttachments(uint64_t owner)
    {
        ImGui::BeginDisabled(!DocumentReady());
        uint64_t remove{};
        bool collider = false, rigid = false, armature = false, animator = false;
        for (auto& c : scene->components)
        {
            if (c.owner != owner)
                continue;
            collider |= IsCollider(c.type);
            rigid |= c.type == "RigidBody";
            armature |= c.type == "Armature";
            animator |= c.type == "Animator";
            ImGui::PushID(Format("component-{}", c.documentID).c_str());
            auto asset = library && !c.scriptAsset.empty() ? library->Find(c.scriptAsset) : std::nullopt;
            auto const& label = c.type == "LuaBehaviour" ? (asset ? asset->path : c.scriptName) : c.type;
            if (ImGui::TreeNodeEx(label.c_str(), ImGuiTreeNodeFlags_DefaultOpen))
            {
                for (auto& f : c.fields)
                {
                    ImGui::PushID(f.name.c_str());
                    UI::Property(c.type == "Armature" ? "Root bone" : f.name.c_str());
                    bool edited = false;
                    if (c.type == "RigidBody" && f.name == "motion")
                    {
                        if (ImGui::BeginCombo("##motion", f.text.c_str()))
                        {
                            for (auto mode : {"static", "kinematic", "dynamic"})
                                if (ImGui::Selectable(mode, f.text == mode))
                                {
                                    f.text = mode;
                                    edited = true;
                                }
                            ImGui::EndCombo();
                        }
                    }
                    else if (c.type == "Animator" && f.name == "speed")
                    {
                        double min = 0, max = 100;
                        edited = ImGui::DragScalar("##speed", ImGuiDataType_Double, &f.number, .01f, &min, &max, "%.3f",
                                                   ImGuiSliderFlags_AlwaysClamp);
                    }
                    else if (IsCollider(c.type) && f.type == ScriptFieldType::Number)
                    {
                        double min = .0001, max = std::numeric_limits<float>::max() / 2;
                        edited = ImGui::DragScalar("##dimension", ImGuiDataType_Double, &f.number, .01f, &min, &max,
                                                   "%.3f", ImGuiSliderFlags_AlwaysClamp);
                    }
                    else
                        edited = DrawComponentField(*this, c, f);
                    if (edited)
                        Edited("Edit Component", Fields(Section::Components));
                    ImGui::PopID();
                }
                auto showAnimator = [&](int root)
                {
                    if (root >= 0)
                    {
                        auto& node = scene->nodes[root];
                        ImGui::TextWrapped("Animator: %s (#%llu)", node.name.c_str(),
                                           (unsigned long long)node.documentID);
                    }
                    else if (root == SceneData::missingAnimator)
                        ImGui::TextWrapped("Missing Animator. Add one on the rig root to enable playback.");
                };
                if (c.type == "Timeline")
                {
                    std::set<int> outputs, seen;
                    for (auto& lane : scene->tracks)
                        if (lane.sequence == c.timeline.sequence)
                            for (auto& strip : lane.strips)
                            {
                                int clip = scene->BoundClip(c, strip.clip);
                                if (clip >= 0 && seen.insert(clip).second)
                                    for (auto& ch : scene->clips[clip].channels)
                                        outputs.insert(scene->AnimatorFor(ch.node));
                            }
                    for (int root : outputs)
                        showAnimator(root);
                }
                if (c.type == "Animator")
                {
                    auto count = std::ranges::count_if(scene->components,
                                                       [&](auto& mesh)
                                                       {
                                                           return mesh.type == "Armature" &&
                                                               mesh.armatureAnimator >= 0 &&
                                                               scene->nodes[mesh.armatureAnimator].documentID == owner;
                                                       });
                    ImGui::TextDisabled("Bound Armatures: %d", int(count));
                    if (!c.mixer.tree.empty())
                        ImGui::TextDisabled("Blend tree replaces the initial clip");
                    if (auto* pkg = scripts.Find(PackageID::Animator))
                        for (auto& panel : pkg->Panels())
                            if (panel.id == "animator.mixer" && ImGui::Button("Edit Blend Tree, Layers & IK"))
                            {
                                panel.open = true;
                                ImGui::SetWindowFocus(
                                    Format("{}###LuaPanel/{}/{}", panel.title, pkg->Entry(), panel.id).c_str());
                            }
                }
                if (c.type == "Armature")
                {
                    showAnimator(c.armatureAnimator);
                    if (!c.armatureIssue.empty())
                        ImGui::TextWrapped("%s", c.armatureIssue.c_str());
                    else if (!c.fields.front().target)
                        ImGui::TextDisabled("Unbound. Showing the mesh in its bind pose.");
                    if (ImGui::Button("Restore imported root"))
                    {
                        auto original = scene->DefaultArmature(owner);
                        if (!original.fields.empty() && scene->BindArmature(c, original.fields.front().target, error))
                            Edited("Restore Armature", Fields(Section::Components));
                    }
                }
                if (c.type == "Timeline" && ImGui::Button("Edit Timeline"))
                {
                    timelineOpen = focusTimeline = true;
                    timelinePinned = false;
                    solo = false;
                    dirty = true;
                    FocusTimeline(c.documentID);
                    track = strip = -1;
                    Inspect(PropertiesTab::Animation);
                }
                if (asset && ImGui::Button("Open Script"))
                    OpenScriptSource(*asset);
                if (asset)
                {
                    ImGui::SameLine();
                    if (ImGui::Button("Refresh Fields"))
                    {
                        ScriptComponent fresh;
                        if (MakeBehaviour(*library, asset->id, fresh, error))
                        {
                            for (auto& f : fresh.fields)
                            {
                                auto old = std::ranges::find(c.fields, f.name, &ScriptField::name);
                                if (old != c.fields.end() && old->type == f.type)
                                    f = *old;
                            }
                            c.fields = std::move(fresh.fields);
                            Edited("Refresh Behaviour Fields", Fields(Section::Components));
                        }
                    }
                    ImGui::SameLine();
                }
                if (ImGui::Button("Remove Component"))
                    remove = c.documentID;
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        if (remove)
        {
            FinishEdit();
            std::erase_if(scene->components, [&](auto& c) { return c.documentID == remove; });
            history.Commit(*scene, "Remove Component", Fields(Section::Components));
        }
        if (ImGui::Button("Add Component"))
            ImGui::OpenPopup("Attach component");
        if (ImGui::BeginPopup("Attach component"))
        {
            auto attach = [&](ScriptComponent c)
            {
                FinishEdit();
                c.owner = owner;
                c.documentID = history.AllocateID();
                if (c.type == "Timeline")
                    c.timeline.sequence = history.AllocateID();
                scene->components.push_back(std::move(c));
                history.Commit(*scene, "Add Component", Fields(Section::Components));
            };
            if (ImGui::MenuItem("Animator", nullptr, false, !animator))
                attach(AnimatorComponent());
            auto binding = scene->DefaultArmature(owner);
            if (!binding.type.empty() && ImGui::MenuItem("Armature", nullptr, false, !armature))
                attach(std::move(binding));
            for (auto type : physicsComponents)
                if (ImGui::MenuItem(type, nullptr, false, IsCollider(type) ? !collider : !rigid))
                    attach(PhysicsComponent(type));
            for (auto& [id, package] : scripts.Packages())
                for (auto& schema : package->Schemas())
                {
                    bool present = std::ranges::any_of(scene->components, [&](auto& c)
                                                       { return c.owner == owner && c.type == schema.type; });
                    if (ImGui::MenuItem(schema.type.c_str(), nullptr, false, !present))
                        attach(schema);
                }
            if (library && ImGui::BeginMenu("Lua Behaviour"))
            {
                auto assets = library->Entries();
                for (auto const& item : *assets)
                    if (item.type == AssetType::Script && ImGui::MenuItem(item.path.c_str()))
                    {
                        ScriptComponent c;
                        if (MakeBehaviour(*library, item.id, c, error))
                            attach(std::move(c));
                    }
                ImGui::EndMenu();
            }
            ImGui::EndPopup();
        }
        ImGui::EndDisabled();
    }

    bool Workspace::CanRunScript() const { return !editFields && DocumentReady(); }

    ScriptContext Workspace::ScriptState()
    {
        ScriptContext ctx{*scene, documentGeneration, selection.PrimaryNode()};
        ctx.library = library.get();
        ctx.iconAtlas = sceneIcons.image;
        ctx.objectPicker = &objectPicker;
        ctx.readOnly = bool(game);
        auto* timeline = scripts.Find(PackageID::Timeline);
        if (!game && !still && timeline && !timeline->TimelineFaulted() &&
            (!scene->clips.empty() || !scene->tracks.empty()))
        {
            auto state = PreviewTransport();
            if (state.end > state.begin)
                ctx.transport = state;
        }
        return ctx;
    }

    void Workspace::RunScript(ScriptPackage& package, size_t command)
    {
        if (!CanRunScript())
            return;
        std::string diagnostic;
        int root;
        auto ctx = ScriptState();
        if (!package.Run(command, ctx, history, diagnostic, &root))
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
        auto* scope = consolePackage ? scripts.Find(*consolePackage) : nullptr;
        const char* preview = scope ? scope->ScopeName().c_str() : "Anonymous";
        float width = std::min(UI::Pixels(150), ImGui::GetContentRegionAvail().x * .32f);
        ImGui::SetNextItemWidth(std::max(1.f, width));
        ImGui::PushStyleVarY(ImGuiStyleVar_FramePadding, (height - ImGui::GetFontSize()) * .5f);
        bool open = ImGui::BeginCombo("##Lua scope", preview);
        ImGui::PopStyleVar();
        if (open)
        {
            if (ImGui::Selectable("Anonymous (default)", !scope))
                consolePackage.reset();
            if (!scope)
                ImGui::SetItemDefaultFocus();
            for (auto& [id, package] : scripts.Packages())
            {
                ImGui::PushID(int(id));
                if (ImGui::Selectable(package->ScopeName().c_str(), consolePackage == id))
                    consolePackage = id;
                ImGui::SetItemTooltip("%s", package->Entry().c_str());
                if (consolePackage == id)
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
        auto* scope = consolePackage ? scripts.Find(*consolePackage) : nullptr;
        if (!scope)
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

    int Workspace::DrawScriptItems(const ScriptPackage& package, std::span<const PanelItem> items)
    {
        bool editing = editFields != 0;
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
                if (DrawComponentField(*this, *c, *field))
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
                auto& command = package.Commands()[item.command];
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
        if (!editing && editFields)
            scriptGesture = true;
        return clicked;
    }

    void Workspace::DrawScriptPanels()
    {
        std::vector<PanelItem> items;
        for (auto& [id, package] : scripts.Packages())
        {
            auto panels = package->Panels();
            for (size_t i = 0; i < panels.size(); ++i)
            {
                auto& panel = panels[i];
                if (panel.mount != PanelMount::Window)
                    continue;
                if (!panel.open)
                {
                    if (panel.immediate)
                        panel.ui.Cancel();
                    continue;
                }
                auto title = Format("{}###LuaPanel/{}/{}", panel.title, package->Entry(), panel.id);
                ImGui::SetNextWindowSize(panel.id == "animator.mixer" ? ImVec2(UI::Pixels(740), UI::Pixels(620))
                                             : panel.immediate        ? ImVec2(UI::Pixels(520), UI::Pixels(240))
                                                                      : ImVec2(UI::Pixels(280), UI::Pixels(150)),
                                         ImGuiCond_FirstUseEver);
                int clicked = -1;
                if (ImGui::Begin(title.c_str(), &panel.open, panel.menuBar ? ImGuiWindowFlags_MenuBar : 0))
                {
                    std::string diagnostic;
                    bool ok;
                    if (panel.immediate)
                    {
                        auto ctx = ScriptState();
                        ctx.readOnly = !CanRunScript() || still;
                        int root;
                        ok = package->DrawImmediate(i, ctx, history, diagnostic, &root);
                        if (ok)
                            ApplyScriptResult(ctx, root);
                    }
                    else
                    {
                        ok = package->Describe(i, ScriptState(), items, diagnostic);
                        ImGui::BeginDisabled(bool(game));
                        clicked = DrawScriptItems(*package, items);
                        ImGui::EndDisabled();
                    }
                    if (!ok)
                    {
                        panel.open = false;
                        LOG(Editor, LogError, "{}", diagnostic);
                        error = diagnostic.c_str();
                    }
                }
                else if (panel.immediate)
                    panel.ui.Cancel();
                ImGui::End();
                if (clicked >= 0)
                    RunScript(*package, size_t(clicked));
            }
        }
    }
} // namespace Editor
