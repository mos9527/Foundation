#include <Fonts/PlexSansIcon.h>
#include <bit>
#include <cstring>
#include <imgui_internal.h>
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    namespace
    {
        // Each light shape uses the bit at its GSLight type index in the low byte.
        static_assert(kGSLightTypeRect < 8);
        enum NodeTypes : uint32_t
        {
            LightNode = 0xff,
            CameraNode = 1 << 8,
            JointNode = 1 << 9,
            MeshNode = 1 << 10,
            GroupNode = 1 << 11,
            EmptyNode = 1 << 12,
            CurveNode = 1 << 13,
            VolumeNode = 1 << 14,
            ProbeNode = 1 << 15
        };

        constexpr struct
        {
            char const* name;
            uint32_t mask;
            SceneIcon icon;
        } nodeTypes[] = {{"probe", ProbeNode, SceneIcon::Probe},     {"camera", CameraNode, SceneIcon::Camera},
                         {"joint", JointNode, SceneIcon::Joint},     {"mesh", MeshNode, SceneIcon::Mesh},
                         {"curve", CurveNode, SceneIcon::Curve},     {"volume", VolumeNode, SceneIcon::Cloud},
                         {"group", GroupNode, SceneIcon::OpenGroup}, {"empty", EmptyNode, SceneIcon::Empty}};

        uint32_t TypeMask(char const* name, size_t length)
        {
            auto matches = [&](char const* type)
            { return strlen(type) == length && ImStrnicmp(type, name, length) == 0; };
            if (matches("light"))
                return LightNode;
            for (auto const& type : nodeTypes)
                if (matches(type.name))
                    return type.mask;
            for (uint32_t shape = kGSLightTypeDirectional; shape <= kGSLightTypeRect; ++shape)
                if (matches(lightNames[shape]))
                    return 1u << shape;
            return 0;
        }

        struct HierarchyFilter
        {
            char query[sizeof(ImGuiTextFilter::InputBuf)]{};
            ImGuiTextFilter names;
            uint32_t types{};
            bool hasType{};

            void Build()
            {
                types = 0;
                hasType = false;
                char* dest = names.InputBuf;
                for (char const* word = query; *word;)
                {
                    if (ImCharIsBlankA(*word) || *word == ',')
                    {
                        *dest++ = *word++;
                        continue;
                    }
                    char const* end = word + strcspn(word, " \t,");
                    if (ImStrnicmp(word, "t:", 2) == 0)
                    {
                        hasType = true;
                        types |= TypeMask(word + 2, end - word - 2);
                        while (ImCharIsBlankA(*end))
                            ++end;
                    }
                    else
                        dest = std::copy(word, end, dest);
                    word = end;
                }
                *dest = 0;
                names.Build();
            }

            bool IsActive() const { return hasType || names.IsActive(); }
            bool Matches(uint32_t mask, char const* name) const
            {
                return (!hasType || (types & mask)) && names.PassFilter(name);
            }
        };

        SceneIcon NodeIcon(uint32_t types, bool open)
        {
            if (types & LightNode)
                return lightSceneIcons[std::countr_zero(types & LightNode)];
            for (auto const& type : nodeTypes)
                if (types & type.mask)
                    return type.mask == GroupNode && !open ? SceneIcon::ClosedGroup : type.icon;
            return SceneIcon::Empty;
        }

        void DrawRowIcon(SceneIconAtlas const& icons, SceneIcon icon, ImVec2 pos)
        {
            float size = ImGui::GetFontSize();
            icons.Draw(icon, pos, pos + ImVec2(size, size), ImGui::GetColorU32(ImVec4(1, 1, 1, 1)));
        }

        constexpr char nodePayloadType[] = "EDITOR_HIERARCHY_NODE";
        struct DraggedNode
        {
            uint64_t document;
            int node;
        };

        void DrawAddItems(Workspace& workspace)
        {
            auto item = [&](char const* label, SceneIcon icon)
            {
                auto pos = ImGui::GetCursorScreenPos();
                // Reserve the native menu icon column for the atlas sprite.
                ImGui::GetCurrentWindow()->DC.MenuColumns.DeclColumns(ImGui::GetFontSize(), 0, 0, 0);
                bool pressed = ImGui::MenuItem(label);
                if (ImGui::IsItemVisible())
                    DrawRowIcon(workspace.sceneIcons, icon, pos);
                return pressed;
            };
            if (item("Empty node", SceneIcon::Empty))
                workspace.AddNode("Empty");
            if (ImGui::BeginMenuEx("Mesh", PSI_617))
            {
                if (item("Cube", SceneIcon::Mesh))
                    workspace.RequestPrimitive(PrimitiveType::Cube);
                if (ImGui::MenuItemEx("Plane", PSI_STOP))
                    workspace.RequestPrimitive(PrimitiveType::Plane);
                if (ImGui::MenuItemEx("UV Sphere...", PSI_GLOBE))
                    workspace.RequestPrimitive(PrimitiveType::UVSphere);
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenuEx("Volume", PSI_CLOUD))
            {
                if (item("Uniform", SceneIcon::Cloud))
                    workspace.RequestPrimitive(PrimitiveType::UniformVolume);
                if (ImGui::MenuItemEx("From NanoVDB...", PSI_FOLDER_OPEN_ALT))
                    RequestOpen(workspace.window, importVolumeEvent);
                ImGui::EndMenu();
            }
            if (item("Reflection Probe", SceneIcon::Probe))
                workspace.AddReflectionProbe();
            if (item("Probe Volume", SceneIcon::Probe))
                workspace.AddProbeVolume();
            if (item("Camera", SceneIcon::Camera))
                workspace.AddCamera();
            if (ImGui::BeginMenuEx("Light", PSI_SUN))
            {
                for (uint32_t type = kGSLightTypeDirectional; type <= kGSLightTypeRect; ++type)
                    if (item(lightNames[type], lightSceneIcons[type]))
                        workspace.AddLight(type);
                ImGui::EndMenu();
            }
            bool first = true;
            for (auto& [id, package] : workspace.scripts.Packages())
            {
                ImGui::PushID(int(id));
                auto commands = package->Commands();
                for (size_t i = 0; i < commands.size(); ++i)
                {
                    const auto& command = commands[i];
                    if (command.addMenuLabel.empty())
                        continue;
                    if (first)
                        ImGui::Separator();
                    first = false;
                    ImGui::PushID(command.id.c_str());
                    if (ImGui::MenuItem(command.addMenuLabel.c_str(), nullptr, false, workspace.CanRunScript()))
                        workspace.RunScript(*package, i);
                    ImGui::PopID();
                }
                ImGui::PopID();
            }
        }

        void DrawSphereDialog(Workspace& workspace)
        {
            auto& draft = workspace.sphereDraft;
            if (!draft)
                return;
            constexpr char title[] = "Add UV Sphere";
            if (!ImGui::IsPopupOpen(title))
                ImGui::OpenPopup(title);
            if (ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            {
                auto& s = draft->sphere;
                ImGui::SliderInt("Rings", &s.rings, s.minRings, s.maxRings, "%d", ImGuiSliderFlags_AlwaysClamp);
                ImGui::SliderInt("Segments", &s.segments, s.minSegments, s.maxSegments, "%d",
                                 ImGuiSliderFlags_AlwaysClamp);
                ImGui::Checkbox("Smoothed normals", &s.smoothNormals);
                ImGui::TextDisabled("%d triangles", 2 * s.segments * (s.rings - 1));
                ImGui::Separator();
                bool create = ImGui::Button("Create");
                ImGui::SameLine();
                bool cancel = ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
                if (cancel || draft->document != workspace.documentGeneration)
                    draft.reset();
                else if (create)
                    workspace.StartLoad(std::move(draft));
                if (!draft)
                    ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
        }
    } // namespace

    void Workspace::DrawAddMenu()
    {
        if (ImGui::BeginMenuEx("Add", PSI_PLUS_SIGN))
        {
            DrawAddItems(*this);
            ImGui::EndMenu();
        }
        else
            ImGui::SetItemTooltip("Add scene item (Shift+A)");
    }

    void Workspace::DrawAddPopup()
    {
        if (ImGui::IsKeyChordPressed(ImGuiMod_Shift | ImGuiKey_A) && !ImGui::GetIO().WantTextInput &&
            !ImGui::IsAnyItemActive() && !ImGui::IsAnyMouseDown() && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup))
            ImGui::OpenPopup("Add scene item");
        if (ImGui::BeginPopup("Add scene item"))
        {
            DrawAddItems(*this);
            ImGui::EndPopup();
        }
    }

    void Workspace::DrawHierarchy()
    {
        DrawSphereDialog(*this);
        if (!UI::BeginPanel("Hierarchy"))
        {
            ImGui::End();
            return;
        }
        if (ImGui::BeginMenuBar())
        {
            ImGui::TextUnformatted(PSI_SITEMAP "  Hierarchy");
            ImGui::EndMenuBar();
        }
        static HierarchyFilter filter;
        ImGui::SetNextItemWidth(-1);
        if (ImGui::InputTextWithHint("##Filter", "Filter scene (e.g. t:light)", filter.query, sizeof(filter.query)))
            filter.Build();
        ImGui::SetItemTooltip(
            "Combine a name and type (t:light Key) or include several types (t:mesh t:camera).\n"
            "Object types include light, camera, joint, mesh, curve, volume, probe, group and empty.\n"
            "Use t:directional, t:point, t:spot, t:disk or t:rect for a light shape.");
        size_t matches = 0;
        hierarchyRows.clear();
        HierarchyRow clicked;
        bool frame = false;
        auto eye = [&](HierarchyRow row, bool shown)
        {
            hierarchyRows.push_back(row);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(shown ? ImGuiCol_Text : ImGuiCol_TextDisabled));
            ImGui::BeginDisabled(game && still && row.kind == HierarchyRow::Node);
            if (ImGui::SmallButton(shown ? PSI_EYE_OPEN "###visibility" : PSI_EYE_CLOSE "###visibility"))
                SetRowVisibility(row, !shown, ImGui::GetIO().KeyAlt);
            ImGui::EndDisabled();
            ImGui::PopStyleColor(2);
            bool group = selection.rows.size() > 1 && selection.rows.contains(row);
            auto target = row.kind == HierarchyRow::Node ? (group ? "selected scene objects" : "scene object")
                                                         : (group ? "selected viewports" : "viewport");
            ImGui::SetItemTooltip("%s %s%s", shown ? "Hide" : "Show", target,
                                  row.kind == HierarchyRow::Node ? "\nAlt-click to include all descendants." : "");
            ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
        };
        int hoveredNode = -1;
        bool overBackground = false;
        int moved = -1, newParent = -1;
        auto dropTarget = [&](int parent)
        {
            if (game || !ImGui::BeginDragDropTarget())
                return;
            auto* payload = ImGui::GetDragDropPayload();
            if (payload->IsDataType(nodePayloadType) && payload->DataSize == sizeof(DraggedNode))
            {
                DraggedNode drag;
                std::memcpy(&drag, payload->Data, sizeof(drag));
                if (drag.document == documentGeneration)
                {
                    if (auto reason = scene->ReparentError(drag.node, parent))
                        ImGui::SetTooltip("%s", reason);
                    else if (ImGui::AcceptDragDropPayload(nodePayloadType))
                    {
                        moved = drag.node;
                        newParent = parent;
                        if (parent >= 0)
                            ImGui::TreeNodeSetOpen(ImGui::GetItemID(), true);
                    }
                }
            }
            ImGui::EndDragDropTarget();
        };
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_WindowBg));
        if (ImGui::BeginChild("Scene objects", {0, -ImGui::GetFrameHeightWithSpacing()}))
        {
            hierarchyTypes.assign(scene->nodes.size(), 0);
            for (auto const& instance : scene->instances)
                hierarchyTypes[instance.node] |= scene->meshes[instance.mesh].source->curve ? CurveNode : MeshNode;
            for (auto const& volume : scene->volumes)
                hierarchyTypes[volume.node] |= VolumeNode;
            for (auto const& region : scene->probeRegions)
                if (region.node >= 0)
                    hierarchyTypes[region.node] |= ProbeNode;
            for (auto const& camera : scene->cameras)
                hierarchyTypes[camera.node] |= CameraNode;
            for (auto const& light : scene->lights)
            {
                auto shape = light.light.flags & kGSLightTypeMask;
                hierarchyTypes[light.node] |= shape <= kGSLightTypeRect ? 1u << shape : 1u;
            }
            auto& ancestors = hierarchyAncestors;
            ancestors.clear();
            int collapsed = -1;
            ImGui::PushID(scene.get());
            for (size_t row = 0; row < scene->order.size(); ++row)
            {
                int i = scene->order[row];
                auto const& n = scene->nodes[i];
                while (!ancestors.empty() && ancestors.back() != n.parent)
                {
                    if (ancestors.back() == collapsed)
                        collapsed = -1;
                    ancestors.pop_back();
                }
                float indent = ImGui::GetStyle().IndentSpacing * (filter.IsActive() ? 0 : ancestors.size());
                bool branch = row + 1 < scene->order.size() && scene->nodes[scene->order[row + 1]].parent == i;
                if (branch)
                    ancestors.push_back(i);
                uint32_t types = hierarchyTypes[i];
                if (n.joint)
                    types |= JointNode;
                if (!types)
                    types = branch ? EmptyNode | GroupNode : EmptyNode;
                if (collapsed >= 0 || !filter.Matches(types, n.name.c_str()))
                    continue;
                ++matches;
                ImGui::PushID(i);
                HierarchyRow item{HierarchyRow::Node, i};
                eye(item, n.visible);
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + indent);
                ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_OpenOnArrow |
                    ImGuiTreeNodeFlags_SpanAvailWidth;
                if (ancestors.size() <= 3 || filter.IsActive())
                    flags |= ImGuiTreeNodeFlags_DefaultOpen;
                if (!branch || filter.IsActive())
                    flags |= ImGuiTreeNodeFlags_Leaf;
                if (selection.rows.contains(item))
                    flags |= ImGuiTreeNodeFlags_Selected;
                // Reserve one em for the icon inside the same selectable tree row.
                bool open = ImGui::TreeNodeEx("node", flags, "\u2003  %s", n.name.c_str());
                if (ImGui::IsItemVisible())
                {
                    auto pos = ImGui::GetItemRectMin();
                    pos.x += ImGui::GetTreeNodeToLabelSpacing();
                    DrawRowIcon(sceneIcons, NodeIcon(types, open), pos);
                }
                if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
                {
                    clicked = item;
                    frame = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
                }
                if (ImGui::IsItemHovered())
                    hoveredNode = i;
                if (!game && ImGui::BeginDragDropSource(ImGuiDragDropFlags_PayloadAutoExpire))
                {
                    DraggedNode drag{documentGeneration, i};
                    ImGui::SetDragDropPayload(nodePayloadType, &drag, sizeof(drag), ImGuiCond_Once);
                    ImGui::TextUnformatted(n.name.c_str());
                    if (selection.PrimaryNode() != i)
                        SelectNode(i);
                    ImGui::EndDragDropSource();
                }
                dropTarget(i);
                if (!open && branch && !filter.IsActive())
                    collapsed = i;
                ImGui::PopID();
            }
            ImGui::PopID();
            bool showAllViews = filter.Matches(CameraNode, "Viewports");
            auto matchesView = [&](auto const& entry)
            {
                return showAllViews || filter.Matches(CameraNode, entry.second.name.c_str());
            };
            if (std::any_of(views.begin(), views.end(), matchesView) &&
                ImGui::TreeNodeEx(PSI_FOLDER_OPEN_ALT "  Viewports",
                                  ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_NoTreePushOnOpen))
            {
                ImGui::PushID("Viewports");
                for (auto const& entry : views)
                {
                    if (!matchesView(entry))
                        continue;
                    auto const& [i, view] = entry;
                    HierarchyRow item{HierarchyRow::Viewport, i};
                    ImGui::PushID(i);
                    eye(item, view.shown);
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetStyle().IndentSpacing);
                    if (ImGui::Selectable(Format(PSI_CAMERA "  {}", view.name).c_str(), selection.rows.contains(item),
                                          ImGuiSelectableFlags_AllowDoubleClick))
                    {
                        clicked = item;
                        frame = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
                    }
                    ImGui::SetItemTooltip("Select this viewport. Double-click to show its pane in Edit.");
                    ImGui::PopID();
                }
                ImGui::PopID();
            }
            if (clicked.index >= 0)
            {
                auto const& io = ImGui::GetIO();
                auto oldPrimary = selection.primary;
                selection.Click(clicked, hierarchyRows, io.KeyCtrl, io.KeyShift);
                if (clicked == selection.primary || selection.primary != oldPrimary)
                    InspectSelection(frame && selection.primary == clicked);
            }
            overBackground = ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered();
            auto avail = ImGui::GetContentRegionAvail();
            if (avail.x > 0 && avail.y > 0 && ImGui::GetDragDropPayload())
            {
                ImGui::Dummy(avail);
                dropTarget(-1);
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
        ImGui::Separator();
        auto* payload = ImGui::GetDragDropPayload();
        if (payload && payload->IsDataType(nodePayloadType))
        {
            ImGui::Selectable("Drop here to move to scene root");
            dropTarget(-1);
        }
        else if (selection.rows.size() > 1)
            ImGui::TextDisabled("%zu selected", selection.rows.size());
        else if (filter.IsActive())
            ImGui::TextDisabled("%zu of %zu objects", matches, scene->order.size());
        else
            ImGui::TextDisabled("Scene collection    %zu objects", scene->order.size());
        if (moved >= 0 && scene->Reparent(moved, newParent))
        {
            SelectNode(moved);
            Edited("Reparent Subtree", Fields(Section::Order) | Fields(Section::Nodes));
        }
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Right) && !ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Right) &&
            (hoveredNode >= 0 || overBackground || ImGui::IsItemHovered()))
        {
            ApplyViewportPick(hoveredNode, PickMode::ContextMenu);
            ImGui::OpenPopup("Hierarchy actions");
        }
        ImGui::SetItemTooltip("Right-click to add at the scene root. Drag an object here to remove its parent.");
        if (ImGui::BeginPopup("Hierarchy actions"))
        {
            DrawSceneContextMenu();
            ImGui::EndPopup();
        }
        ImGui::End();
    }
} // namespace Editor
