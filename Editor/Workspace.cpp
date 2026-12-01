#include "Workspace.hpp"
#include <Fonts/PlexSansIcon.h>
#include <ImGuizmo.h>
#include <cmath>
#include <imgui_internal.h>
#include "Style.hpp"

namespace Editor
{
    void RequestOpen(SDL_Window* window, FileEvent event)
    {
        static const SDL_DialogFileFilter scenes{"glTF scenes", "gltf;glb"}, hdri{"Radiance HDR images", "hdr"};
        SDL_ShowOpenFileDialog(
            [](void* mode, char const* const* list, int)
            {
                if (!list || !list[0])
                    return;
                SDL_Event e{};
                e.type = SDL_EVENT_USER;
                e.user.code = static_cast<int>(reinterpret_cast<intptr_t>(mode));
                e.user.data1 = SDL_strdup(list[0]);
                if (!SDL_PushEvent(&e))
                    SDL_free(e.user.data1);
            },
            reinterpret_cast<void*>(static_cast<intptr_t>(event)), window,
            event == environmentPathEvent ? &hdri : &scenes, 1, nullptr, false);
    }
    int Workspace::AddNode(String name, mat4 const* world)
    {
        int index = int(scene->nodes.size());
        Node n{.name = std::move(name), .parent = selected};
        if (world)
            n.rest = Transform::FromMatrix(selected >= 0 ? inverse(scene->nodes[selected].world) * *world : *world);
        else if (selected >= 0)
            n.rest.position = scene->nodes[selected].origin;
        auto insert = scene->order.end();
        if (selected >= 0)
            insert = std::find(scene->order.begin(), scene->order.end(), selected) + 1;
        scene->order.insert(insert, index);
        scene->nodes.push_back(std::move(n));
        selected = index;
        track = strip = -1;
        Inspect(PropertiesTab::Object);
        dirty = true;
        return index;
    }
    void Workspace::AddCamera()
    {
        Transform pose;
        auto camera = views.at(focused).ResolveCamera(*scene, pose);
        auto world = pose.Matrix();
        camera.node = AddNode(Format("Camera {}", scene->cameras.size() + 1), &world);
        scene->cameras.push_back(camera);
    }
    void Workspace::AddLight(uint32_t type)
    {
        auto const& v = views.at(focused);
        Transform pose;
        v.ResolveCamera(*scene, pose);
        mat4 world = pose.Matrix();
        world[3] -= world[2] * std::max(.5f, v.distance);
        int node = AddNode(Format("{} light", lightNames[type]), &world);
        SceneLight light{node,
                         {.flags = to_integer(GSLightFlagsBits::UseShadow),
                          .color = {1, .92f, .78f},
                          .power = type == kGSLightTypeDirectional ? 1.f : 10.f}};
        light.SetType(type);
        scene->lights.push_back(light);
    }
    void Workspace::CancelPicks()
    {
        for (auto& [id, view] : views)
        {
            view.pickX = -1;
            view.pickSubmitted = view.pickForMenu = false;
        }
    }
    void Workspace::SelectNode(int node, bool toggle)
    {
        CancelPicks();
        selected = toggle && selected == node ? -1 : node;
        activeMaterial = -1;
        Inspect(selected >= 0 ? PropertiesTab::Object : PropertiesTab::Render);
        track = strip = -1;
    }

    void Workspace::DeleteSelected()
    {
        auto cameraMap = scene->DeleteSubtree(selected);
        for (auto& [id, view] : views)
        {
            if (view.sceneCamera >= 0)
            {
                view.sceneCamera = cameraMap[view.sceneCamera];
                view.reset = true;
            }
            if (view.lastSceneCamera >= 0)
                view.lastSceneCamera = cameraMap[view.lastSceneCamera];
            view.pressedGizmoNode = -1;
        }
        SelectNode(-1, false);
        dirty = true;
    }
    void Workspace::DrawObjectMenu()
    {
        ImGui::TextDisabled("%s", selected >= 0 ? scene->nodes[selected].name.c_str() : "No selection");
        ImGui::Separator();
        ImGui::BeginDisabled(selected < 0);
        if (ImGui::MenuItem("Frame Selected", "F"))
            FrameSelected();
        if (ImGui::BeginMenu("Set Origin"))
        {
            auto& node = scene->nodes[selected];
            bool geometry = std::any_of(scene->meshes.begin(), scene->meshes.end(),
                                        [&](Mesh const& mesh) { return mesh.node == selected; });
            if (ImGui::MenuItem("Geometry Center", nullptr, false, geometry))
                node.origin = scene->GeometryCenter(selected);
            if (ImGui::MenuItem("World Origin", nullptr, false, determinant(mat3(node.world)) != 0))
                node.origin = float3(inverse(node.world)[3]);
            ImGui::EndMenu();
        }
        auto camera = std::find_if(scene->cameras.begin(), scene->cameras.end(),
                                   [&](SceneCamera const& c) { return c.node == selected; });
        if (camera != scene->cameras.end() && ImGui::BeginMenu("Align View"))
        {
            auto& view = views.at(focused);
            auto& node = scene->nodes[selected];
            bool validPose = determinant(mat3(node.world)) != 0;
            if (ImGui::MenuItem("Editor Orbit to Camera", nullptr, false, validPose))
            {
                view.BindCamera(int(camera - scene->cameras.begin()));
                view.BeginNavigation(*scene);
                view.RestoreOrbitDistance();
            }
            if (ImGui::MenuItem("Camera to Editor Orbit", nullptr, false, validPose))
            {
                auto local = view.OrbitPose().Matrix();
                if (node.parent >= 0)
                    local = inverse(scene->nodes[node.parent].world) * local;
                // Preserve the signed scale when extracting the camera's local rotation under a mirrored transform.
                node.AlignPose(Transform::FromMatrix(glm::scale(local, sign(node.pose.scale))));
                dirty = true;
            }
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Delete"))
            DeleteSelected();
        ImGui::SetItemTooltip("Delete the selected object and its children");
        ImGui::EndDisabled();
    }
    void Workspace::FrameSelected(bool allViews)
    {
        if (!scene)
            return;
        if (selected >= 0)
            for (auto const& camera : scene->cameras)
                if (camera.node == selected)
                {
                    auto pose = Transform::FromMatrix(scene->nodes[selected].world);
                    for (auto& [id, view] : views)
                        if (id == focused || allViews)
                            view.FrameCamera(pose);
                    return;
                }
        float3 lo(FLT_MAX), hi(-FLT_MAX);
        bool found = false;
        for (auto const& m : scene->meshes)
        {
            if (selected >= 0 && m.node != selected)
                continue;
            if (selected < 0 && scene->name == "Manipulator" && scene->nodes[m.node].name == "Stage")
                continue;
            for (size_t i = 0; i < m.vertices.size(); ++i)
            {
                float3 p = scene->nodes[m.node].world * float4(m.PosedPosition(i), 1);
                lo = min(lo, p);
                hi = max(hi, p);
                found = true;
            }
        }
        if (!found && selected >= 0)
        {
            lo = float3(scene->nodes[selected].world[3]) - float3(.2f);
            hi = lo + float3(.4f);
            found = true;
        }
        if (!found)
            return;
        for (auto& [i, v] : views)
            if (i == focused || allViews)
            {
                v.sceneCamera = -1;
                v.target = (lo + hi) * .5f;
                v.distance = std::max(.25f, length(hi - lo) * 1.25f);
                v.orthoHalfHeight = v.distance * std::tan(radians(v.fov) * .5f);
                v.reset = true;
            }
    }
    void Workspace::Draw()
    {
        ImGuizmo::BeginFrame();
        if (!ImGui::GetIO().WantTextInput && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
        {
            if (ImGui::IsKeyPressed(ImGuiKey_F3))
                palette = true;
            if (ImGui::IsKeyPressed(ImGuiKey_F))
                FrameSelected();
            if (ImGui::IsKeyPressed(ImGuiKey_G))
                operation = 0;
            if (ImGui::IsKeyPressed(ImGuiKey_R))
                operation = 1;
            if (ImGui::IsKeyPressed(ImGuiKey_Q))
                operation = 2;
            if (animation && ImGui::IsKeyPressed(ImGuiKey_Space) && !scene->clips.empty())
                playing = !playing;
        }
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(UI::Pixels(8), UI::Pixels(12)));
        if (ImGui::BeginMainMenuBar())
        {
            ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.35f);
            ImGui::TextUnformatted("Foundation");
            ImGui::PopFont();
            ImGui::Separator();
            if (ImGui::BeginMenu("File"))
            {
                if (ImGui::MenuItem("Open scene..."))
                    RequestOpen(window);
                if (ImGui::MenuItem("Append scene..."))
                    RequestOpen(window, appendSceneEvent);
                if (ImGui::MenuItem("Quit"))
                    running = false;
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Render"))
            {
                if (ImGui::MenuItem("Render image..."))
                    openRender = true;
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Edit"))
            {
                if (ImGui::MenuItem("Find command", "F3"))
                    palette = true;
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("View"))
            {
                if (ImGui::MenuItem("Split camera view", nullptr, false, !animation))
                    SplitView();
                if (ImGui::MenuItem("Close camera view", nullptr, false, !animation && panes.children[0]))
                    CloseView();
                ImGui::MenuItem("Transform gizmos", nullptr, &gizmos);
                ImGui::MenuItem("Skeleton overlay", nullptr, &bones);
                ImGui::MenuItem("Light gizmos", nullptr, &showLights);
                ImGui::MenuItem("Camera gizmos", nullptr, &showCameras);
                ImGui::MenuItem("Light BVH bounds", nullptr, &showLightBVH);
                ImGui::MenuItem("Floor grid", nullptr, &showGrid);
                if (ImGui::MenuItem("Frame selected", "F"))
                    FrameSelected();
                ImGui::EndMenu();
            }
            ImGui::Separator();
            if (ImGui::BeginMenu("Window"))
            {
                const char* panels[] = {"Render Graph", "Profiler", "Memory", "Console"};
                for (int i = 0; i < IM_ARRAYSIZE(panels); ++i)
                    if (ImGui::MenuItem(panels[i]))
                    {
                        animation = false;
                        graphTab = i;
                        if (i == 0)
                            graphResources = false;
                        ImGui::SetWindowFocus("Render graph###Analysis");
                    }
                ImGui::Separator();
                if (ImGui::MenuItem("Reset workspace layout"))
                    resetLayout = true;
                ImGui::EndMenu();
            }
            if (UI::ToolbarTab(PSI_SITEMAP "  Rendering", !animation))
                animation = false;
            if (UI::ToolbarTab(PSI_PLAY_CIRCLE "  Animation", animation))
                animation = true;
            if (ImGui::GetWindowWidth() > UI::Pixels(860))
            {
                ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowWidth() * .52f));
                ImGui::TextDisabled(PSI_FILE_ALT "  %s", scene->name.c_str());
            }
            ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 10, ImGui::GetWindowWidth() - UI::Pixels(172)));
            if (ImGui::MenuItem("Find command   F3"))
                palette = true;
            ImGui::EndMainMenuBar();
        }
        ImGui::PopStyleVar();
        DrawPalette();
        Focus(animation ? poseView : renderFocus);
        DrawStatus();
        auto* vp = ImGui::GetMainViewport();
        auto dock = ImGui::GetID("Foundation Workspace");
        if (resetLayout)
        {
            ImGui::DockBuilderRemoveNode(dock);
            resetLayout = false;
        }
        if (!ImGui::DockBuilderGetNode(dock))
        {
            ImGui::DockBuilderAddNode(dock, ImGuiDockNodeFlags_DockSpace);
            ImGui::DockBuilderSetNodeSize(dock, vp->WorkSize);
            ImGuiID center = dock, left, right, bottom;
            ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, .19f, &right, &center);
            ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, .39f, &bottom, &center);
            ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, .18f, &left, &center);
            ImGui::DockBuilderDockWindow("Hierarchy", left);
            ImGui::DockBuilderDockWindow("Inspector", right);
            ImGui::DockBuilderDockWindow("Viewports", center);
            ImGui::DockBuilderDockWindow("Render graph###Analysis", bottom);
            ImGui::DockBuilderFinish(dock);
        }
        ImGui::DockSpaceOverViewport(dock, vp);
        DrawHierarchy();
        DrawInspector();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        if (UI::BeginPanel("Viewports", ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
        {
            if (ImGui::BeginMenuBar())
            {
                ImGui::TextUnformatted(animation ? PSI_LINK "  Pose preview" : PSI_LIST_ALT "  Viewports");
                ImGui::Separator();
                if (animation)
                    ImGui::Checkbox("Armature", &bones);
                else
                {
                    if (ImGui::Button("Split"))
                        SplitView();
                    ImGui::SetItemTooltip("Split the focused camera view");
                    if (panes.children[0])
                    {
                        if (ImGui::Button("Close"))
                            CloseView();
                        ImGui::SetItemTooltip("Close the focused camera view");
                        if (ImGui::BeginMenu("Sync to"))
                        {
                            auto const& source = views.at(renderFocus);
                            for (auto& [id, dest] : views)
                                if (id != poseView && id != renderFocus && ImGui::MenuItem(dest.name.c_str()))
                                {
                                    static_cast<CameraFraming&>(dest) = source;
                                    if (dest.sceneCamera < 0 && source.pipeline == Pipeline::Raster &&
                                        !IsMatrixProjection(dest.projection))
                                        dest.projection = 0;
                                    dest.reset = true;
                                }
                            ImGui::EndMenu();
                        }
                    }
                }
                ImGui::EndMenuBar();
            }
            if (animation)
                DrawViewport(poseView);
            else
                DrawPanes(panes, ImGui::GetCursorScreenPos(), ImGui::GetContentRegionAvail());
        }
        ImGui::End();
        ImGui::PopStyleVar();
        if (animation)
            DrawTimeline();
        else
            DrawGraph();
        DrawImageRender();
        if (!error.empty() && !ImGui::IsPopupOpen("Import failed"))
            ImGui::OpenPopup("Import failed");
        ImGui::SetNextWindowSize({std::min(UI::Pixels(480), vp->WorkSize.x * .9f), 0});
        if (ImGui::BeginPopupModal("Import failed", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            ImGui::TextWrapped("%s", error.c_str());
            if (ImGui::Button("Close"))
            {
                error.clear();
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    }
    Workspace::CameraPane* Workspace::CameraPane::Find(int id, CameraPane*& parent)
    {
        if (!children[0])
            return view == id ? this : nullptr;
        for (auto& child : children)
            if (auto* found = child->Find(id, parent))
            {
                if (found == child.get())
                    parent = this;
                return found;
            }
        return nullptr;
    }
    void Workspace::SplitView()
    {
        CameraPane* parent{};
        auto* pane = panes.Find(renderFocus, parent);
        auto const& source = views.at(renderFocus);
        int id = nextView++;
        auto& copy = views[id];
        static_cast<CameraSettings&>(copy) = source;
        copy.name = Format("Camera {}", id);
        pane->sideBySide = source.extent.x >= source.extent.y;
        pane->children[0] = ConstructUnique<CameraPane>(GLOBAL_ALLOC);
        pane->children[0]->view = renderFocus;
        pane->children[1] = ConstructUnique<CameraPane>(GLOBAL_ALLOC);
        pane->children[1]->view = id;
        Focus(id);
    }
    void Workspace::CloseView()
    {
        CameraPane* parent{};
        auto* pane = panes.Find(renderFocus, parent);
        if (!parent)
            return;
        int closed = renderFocus;
        auto sibling = std::move(parent->children[pane == parent->children[0].get() ? 1 : 0]);
        *parent = std::move(*sibling);
        while (parent->children[0])
            parent = parent->children[0].get();
        Focus(parent->view);
        if (pinnedView == closed)
            pinnedView = -1;
        if (renderCamera == closed)
            renderCamera = focused;
        device->WaitIdle();
        views.at(closed).Destroy();
        views.erase(closed);
    }
    void Workspace::DrawPanes(CameraPane& pane, ImVec2 origin, ImVec2 size)
    {
        if (size.x < 1 || size.y < 1)
            return;
        if (!pane.children[0])
        {
            ImGui::SetCursorScreenPos(origin);
            ImGui::PushID(pane.view);
            if (ImGui::BeginChild("Camera pane", size, 0,
                                  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
                DrawViewport(pane.view);
            ImGui::EndChild();
            ImGui::PopID();
            return;
        }
        auto axis = pane.sideBySide ? ImGuiAxis_X : ImGuiAxis_Y;
        float gap = UI::Pixels(4);
        float available = size[axis] - gap;
        if (available < 2)
            return;
        float minimum = std::min(UI::Pixels(80), available * .5f);
        float first = std::clamp(std::floor(available * pane.ratio), minimum, available - minimum);
        float second = available - first;
        ImRect bar(origin, {origin.x + size.x, origin.y + size.y});
        bar.Min[axis] += first;
        bar.Max[axis] = bar.Min[axis] + gap;
        if (ImGui::SplitterBehavior(bar, ImGui::GetID(&pane), axis, &first, &second, minimum, minimum))
            pane.ratio = first / available;
        size[axis] = first;
        DrawPanes(*pane.children[0], origin, size);
        origin[axis] += first + gap;
        size[axis] = second;
        DrawPanes(*pane.children[1], origin, size);
    }
    void Workspace::DrawViewport(int i)
    {
        auto& v = views.at(i);
        float width = ImGui::GetContentRegionAvail().x, side = ImGui::GetFrameHeight();
        float gap = ImGui::GetStyle().ItemSpacing.x;
        auto title = Format(PSI_CAMERA "  {}", v.name);
        bool rayQueries = device->GetCapabilities().raytracingInline;
        if (width < ImGui::CalcTextSize(title.c_str()).x + 3 * (side + gap) + 2 * ImGui::GetStyle().FramePadding.x)
        {
            ImGui::SetNextItemWidth(width);
            ImGui::SetNextWindowSizeConstraints({UI::Pixels(210), 0}, {FLT_MAX, FLT_MAX});
            if (ImGui::BeginCombo("##viewSettings", title.c_str()))
            {
                Focus(i);
                UI::Property("Camera");
                SceneCameraCombo(v, *scene);
                UI::Property("Renderer");
                if (PipelineCombo(v, rayQueries))
                    selectedPass = -1;
                UI::Property("Debug view");
                if (DisplayCombo(v))
                    selectedPass = -1;
                ImGui::EndCombo();
            }
        }
        else
        {
            if (UI::ToolbarTab(title.c_str(), focused == i))
                Focus(i);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(
                std::clamp(ImGui::GetContentRegionAvail().x - 4 * (side + gap), side, UI::Pixels(140)));
            if (SceneCameraCombo(v, *scene))
                Focus(i);
            ImGui::SameLine();
            bool changed = ShadingRow(v, true, rayQueries, side + gap);
            ImGui::SameLine();
            auto divider = ImGui::GetCursorScreenPos();
            divider.x -= gap * .5f;
            ImGui::GetWindowDrawList()->AddLine({divider.x, divider.y + UI::Pixels(2)},
                                                {divider.x, divider.y + side - UI::Pixels(2)},
                                                ImGui::GetColorU32(ImGuiCol_Separator));
            changed |= ShadingRow(v, false, rayQueries);
            if (changed)
            {
                Focus(i);
                selectedPass = -1;
            }
        }
        auto p = ImGui::GetCursorScreenPos();
        auto avail = ImGui::GetContentRegionAvail();
        avail.y -= ImGui::GetTextLineHeightWithSpacing() + 3;
        if (avail.x < 2 || avail.y < 2)
            return;
        auto scale = ImGui::GetIO().DisplayFramebufferScale;
        float fraction = v.resolutionPercent * .01f;
        RHIExtent2D size{uint32_t(std::max(1.f, avail.x * scale.x * fraction)),
                         uint32_t(std::max(1.f, avail.y * scale.y * fraction))};
        v.rebuild |= v.drawLightBVH != showLightBVH;
        v.drawLightBVH = showLightBVH;
        if (v.rebuild || !v.graph || size.x != v.extent.x || size.y != v.extent.y)
        {
            device->WaitIdle();
            v.Build(device, *pipelineCache, jobs.get(), *scene, size);
            if (focused == i)
                selectedPass = -1;
        }
        v.visible = true;
        auto col = ImGui::GetStyleColorVec4(ImGuiCol_CheckMark);
        v.outlineColor = {col.x, col.y, col.z, col.w};
        auto grid = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
        bool matrixProjection = IsMatrixProjection(v.ubo.cameraProjection);
        v.gridColor = {grid.x, grid.y, grid.z, showGrid ? grid.w * .4f : 0.f};
        ImGui::Image(v.image, avail);
        bool hovered = ImGui::IsItemHovered();
        auto& io = ImGui::GetIO();
        auto* dl = ImGui::GetWindowDrawList();
        if (focused == i)
            dl->AddLine(p, {p.x + avail.x, p.y}, ImGui::GetColorU32(ImGuiCol_TabSelectedOverline), UI::Pixels(2));
        if (hovered && (ImGui::IsMouseClicked(0) || ImGui::IsMouseClicked(1) || ImGui::IsMouseClicked(2)))
            Focus(i);
        auto project = [&](float3 pt, ImVec2& screen)
        {
            auto q = v.ubo.proj * v.ubo.view * float4(pt, 1);
            if (q.w <= .001f || q.z > q.w || q.z < 0)
                return false;
            screen = {p.x + (q.x / q.w * .5f + .5f) * avail.x, p.y + (.5f - q.y / q.w * .5f) * avail.y};
            return true;
        };
        dl->PushClipRect(p, {p.x + avail.x, p.y + avail.y}, true);
        if (animation && bones && matrixProjection)
        {
            for (int node : scene->order)
            {
                auto const& n = scene->nodes[node];
                if (n.joint && n.parent >= 0)
                {
                    ImVec2 a, b;
                    if (project(float3(n.world[3]), a) && project(float3(scene->nodes[n.parent].world[3]), b))
                    {
                        dl->AddLine(a, b, ImGui::GetColorU32(ImGuiCol_PlotLines), UI::Pixels(2));
                        dl->AddCircleFilled(a, UI::Pixels(3), ImGui::GetColorU32(ImGuiCol_CheckMark));
                    }
                }
            }
        }
        int hoveredGizmoNode = DrawSceneGizmos(v, p, avail, hovered);
        ImDrawListSplitter layers;
        layers.Split(dl, 2);
        // Submit overlay widgets first for hit testing and draw them above the object handles.
        layers.SetCurrentChannel(dl, 1);
        bool overGizmo = DrawNavigation(i, p, avail);
        if (focused == i && avail.x > UI::Pixels(160) && avail.y > UI::Pixels(160))
        {
            auto resume = ImGui::GetCursorScreenPos();
            auto tool = [&](int op, const char* icon, const char* hint)
            {
                ImGui::SetCursorScreenPos({p.x + UI::Pixels(9), p.y + UI::Pixels(10 + 27 * (op + 1))});
                ImGui::PushStyleColor(ImGuiCol_Button,
                                      ImGui::GetStyleColorVec4((op < 0 ? !gizmos : gizmos && operation == op)
                                                                   ? ImGuiCol_Header
                                                                   : ImGuiCol_FrameBg));
                if (ImGui::Button(icon, {UI::Pixels(26), UI::Pixels(26)}))
                {
                    gizmos = op >= 0;
                    if (gizmos)
                        operation = op;
                }
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered())
                {
                    overGizmo = true;
                    ImGui::SetTooltip("%s", hint);
                }
            };
            tool(-1, PSI_SCREENSHOT, "Select");
            tool(0, PSI_MOVE, "Move (G) - hold Ctrl for 1-unit steps");
            tool(1, PSI_UNDO, "Rotate (R) - hold Ctrl for 15-degree steps");
            tool(2, PSI_RESIZE_FULL, "Scale (Q) - hold Ctrl for 0.1 steps");
            ImGui::SetCursorScreenPos(resume);
        }
        if (ImGui::IsMouseClicked(0))
            v.pressedGizmoNode = overGizmo ? -1 : hoveredGizmoNode;
        bool overControls = overGizmo;
        ImVec2 gizmoCenter;
        layers.SetCurrentChannel(dl, 0);
        if (gizmos && focused == i && selected >= 0 && matrixProjection &&
            project(float3(scene->nodes[selected].OriginWorld()[3]), gizmoCenter))
        {
            auto& node = scene->nodes[selected];
            mat4 world = node.OriginWorld();
            ImGuizmo::SetOrthographic(v.ubo.cameraProjection == to_integer(CameraProjection::Orthographic));
            ImGuizmo::SetDrawlist(dl);
            ImGuizmo::SetRect(p.x, p.y, avail.x, avail.y);
            ImGuizmo::SetID(i + 1);
            constexpr ImGuizmo::OPERATION ops[] = {ImGuizmo::TRANSLATE, ImGuizmo::ROTATE, ImGuizmo::SCALE};
            constexpr float snap[][3] = {{1, 1, 1}, {15, 15, 15}, {.1f, .1f, .1f}};
            if (ImGuizmo::Manipulate(&v.ubo.view[0][0], &v.ubo.proj[0][0], ops[operation], ImGuizmo::LOCAL,
                                     &world[0][0], nullptr, io.KeyCtrl ? snap[operation] : nullptr))
            {
                auto local = node.parent < 0 ? world : inverse(scene->nodes[node.parent].world) * world;
                node.SetRestAtOrigin(Transform::FromMatrix(local), float3(0));
                dirty = true;
            }
            overGizmo |= ImGuizmo::IsOver() || ImGuizmo::IsUsing();
        }
        layers.Merge(dl);
        dl->PopClipRect();
        if (hovered && !overGizmo && ImGui::IsMouseClicked(0))
            v.leftDrag = LeftDrag::Orbit;
        if (hovered && !overControls && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && !ImGui::IsMouseDown(0))
            v.panDrag = true;
        bool freeInput = !io.WantTextInput && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
        bool leftDown = ImGui::IsMouseDown(ImGuiMouseButton_Left);
        bool viewportHold = leftDown && v.leftDrag != LeftDrag::None && focused == i;
        bool keys = focused == i && freeInput &&
            (leftDown ? viewportHold : (hovered || ImGui::IsWindowFocused()) && !ImGui::IsAnyItemActive());
        bool pan = v.panDrag && ImGui::IsMouseDragging(1);
        bool wheel = hovered && !overGizmo && io.MouseWheel != 0;
        float walk = keys ? float(ImGui::IsKeyDown(ImGuiKey_W)) - float(ImGui::IsKeyDown(ImGuiKey_S)) : 0;
        float strafe = keys ? float(ImGui::IsKeyDown(ImGuiKey_D)) - float(ImGui::IsKeyDown(ImGuiKey_A)) : 0;
        if (viewportHold && (walk || strafe))
            v.leftDrag = LeftDrag::Fly;
        ImVec2 look{};
        if (viewportHold && freeInput)
        {
            if (SDL_GetWindowRelativeMouseMode(window))
                look = relativeMotion;
            else if (v.leftDrag == LeftDrag::Fly || ImGui::IsMouseDragging(ImGuiMouseButton_Left))
            {
                if (ImGui::IsMouseDragging(ImGuiMouseButton_Left))
                    look = io.MouseDelta;
                SDL_SetWindowRelativeMouseMode(window, true);
            }
        }
        bool fly = keys && !animation && ImGui::IsKeyPressed(ImGuiKey_Space, false);
        if (look.x || look.y || pan || wheel || walk || strafe || fly)
        {
            v.BeginNavigation(*scene);
            if (look.x || look.y)
                v.Orbit(look, v.leftDrag == LeftDrag::Fly);
            if (pan)
                v.Pan(io.MouseDelta, avail.y);
            if (wheel)
                v.Zoom(io.MouseWheel);
            if (walk || strafe)
                v.target += v.rotation * normalize(float3(strafe, 0, -walk)) *
                    (v.moveSpeed * (io.KeyShift ? 4.f : 1.f) * std::min(io.DeltaTime, .1f));
            if (fly)
            {
                if (v.distance > 0)
                {
                    if (v.projection == int(CameraProjection::Orthographic))
                        v.SetProjection(int(CameraProjection::Perspective));
                    v.orbitDistance = v.distance;
                    v.target += v.rotation * float3(0, 0, v.distance);
                    v.distance = 0;
                }
                else
                    v.RestoreOrbitDistance();
            }
            // Progressive samples belong to one camera pose. RELAX reprojects moving views.
            v.ubo.accumulatedFrames = 0;
        }
        auto pickAtMouse = [&]
        {
            CancelPicks();
            v.pickX = std::clamp(int((io.MousePos.x - p.x) * size.x / avail.x), 0, int(size.x) - 1);
            v.pickY = std::clamp(int((io.MousePos.y - p.y) * size.y / avail.y), 0, int(size.y) - 1);
        };
        if (ImGui::IsMouseReleased(0) && hovered && !ImGui::IsMouseDragPastThreshold(0))
        {
            if (!overGizmo && hoveredGizmoNode >= 0 && hoveredGizmoNode == v.pressedGizmoNode)
                SelectNode(hoveredGizmoNode);
            else if (v.leftDrag == LeftDrag::Orbit && !overGizmo)
                pickAtMouse();
        }
        if (v.panDrag && hovered && !overControls && ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
            !ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Right))
        {
            if (overGizmo || hoveredGizmoNode >= 0)
                SelectNode(overGizmo ? selected : hoveredGizmoNode, false);
            else
            {
                pickAtMouse();
                v.pickForMenu = true;
            }
            ImGui::OpenPopup("Object actions");
        }
        if (ImGui::BeginPopup("Object actions"))
        {
            if (v.pickForMenu)
                ImGui::TextDisabled("Picking object...");
            else
                DrawObjectMenu();
            ImGui::EndPopup();
        }
        else if (v.pickForMenu)
            CancelPicks();
        if (!leftDown)
        {
            v.leftDrag = LeftDrag::None;
            v.pressedGizmoNode = -1;
        }
        if (!ImGui::IsMouseDown(1))
            v.panDrag = false;
        ImGui::TextDisabled("  %s     %u x %u",
                            v.pipeline == Pipeline::Raster && v.display == Display::Normals
                                ? "GBuffer 1"
                                : outputs[int(v.display)].name,
                            size.x, size.y);
        if (v.pipeline == Pipeline::Progressive)
        {
            ImGui::SameLine();
            ImGui::Text("%u spp", v.ubo.accumulatedFrames);
        }
    }
    void Workspace::Focus(int i)
    {
        if (focused != i)
        {
            auto& previous = views.at(focused);
            previous.panDrag = false;
            if (previous.leftDrag != LeftDrag::None)
            {
                previous.leftDrag = LeftDrag::None;
                SDL_SetWindowRelativeMouseMode(window, false);
            }
            focused = i;
            if (i != poseView)
                renderFocus = i;
            selectedPass = -1;
        }
    }
    void Workspace::DrawStatus()
    {
        auto* vp = ImGui::GetMainViewport();
        if (ImGui::BeginViewportSideBar("##Editor status", vp, ImGuiDir_Down, UI::Pixels(25),
                                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings |
                                            ImGuiWindowFlags_MenuBar))
        {
            if (ImGui::BeginMenuBar())
            {
                ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_PlotLines), PSI_BULLET);
                ImGui::TextUnformatted("Scene ready");
                ImGui::Separator();
                if (selected >= 0)
                    ImGui::TextDisabled("%s  /  %s", scene->name.c_str(), scene->nodes[selected].name.c_str());
                else
                    ImGui::TextDisabled("%s  /  %s", views.at(focused).name.c_str(),
                                        pipelineNames[int(views.at(focused).pipeline)]);
                if (vp->Size.x > UI::Pixels(650))
                {
                    ImGui::SameLine(vp->Size.x - UI::Pixels(234));
                    ImGui::TextDisabled("Frame %d", int(std::lround((solo ? clipTime : playhead) * 24)));
                    ImGui::Separator();
                    ImGui::TextDisabled("Vulkan");
                    ImGui::Separator();
                    ImGui::TextDisabled("%.0f FPS", ImGui::GetIO().Framerate);
                }
                ImGui::EndMenuBar();
            }
        }
        ImGui::End();
    }
    void Workspace::DrawHierarchy()
    {
        if (!UI::BeginPanel("Hierarchy"))
        {
            ImGui::End();
            return;
        }
        if (ImGui::BeginMenuBar())
        {
            ImGui::TextUnformatted(PSI_SITEMAP "  Hierarchy");
            if (ImGui::BeginMenu("Add"))
            {
                if (ImGui::MenuItem("Empty node"))
                    AddNode("Empty");
                if (ImGui::MenuItem("Camera"))
                    AddCamera();
                if (ImGui::BeginMenu("Light"))
                {
                    for (uint32_t type = kGSLightTypeDirectional; type <= kGSLightTypeRect; ++type)
                        if (ImGui::MenuItem(lightNames[type]))
                            AddLight(type);
                    ImGui::EndMenu();
                }
                ImGui::EndMenu();
            }
            ImGui::EndMenuBar();
        }
        static ImGuiTextFilter filter;
        ImGui::SetNextItemWidth(-1);
        if (ImGui::InputTextWithHint("##Filter", "Filter scene", filter.InputBuf, sizeof(filter.InputBuf)))
            filter.Build();
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_WindowBg));
        if (ImGui::BeginChild("Scene objects", {0, -ImGui::GetFrameHeightWithSpacing()}))
        {
            auto& ancestors = hierarchyAncestors;
            ancestors.clear();
            int collapsed = -1;
            bool openMenu = false;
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
                if (collapsed >= 0 || !filter.PassFilter(n.name.c_str()))
                    continue;
                ImGui::PushID(i);
                if (indent > 0)
                    ImGui::Indent(indent);
                ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_OpenOnArrow |
                    ImGuiTreeNodeFlags_SpanAvailWidth;
                if (ancestors.size() <= 3 || filter.IsActive())
                    flags |= ImGuiTreeNodeFlags_DefaultOpen;
                if (!branch || filter.IsActive())
                    flags |= ImGuiTreeNodeFlags_Leaf;
                if (selected == i)
                    flags |= ImGuiTreeNodeFlags_Selected;
                bool open = ImGui::TreeNodeEx("node", flags, "%s  %s",
                                              n.joint      ? PSI_LINK
                                                  : branch ? PSI_FOLDER_OPEN_ALT
                                                           : PSI_ARCHIVE,
                                              n.name.c_str());
                if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
                    SelectNode(i, !ImGui::IsMouseDoubleClicked(0));
                if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0) && !ImGui::IsItemToggledOpen())
                    FrameSelected();
                if (ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
                    !ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Right))
                {
                    SelectNode(i, false);
                    openMenu = true;
                }
                if (!open && branch && !filter.IsActive())
                    collapsed = i;
                if (indent > 0)
                    ImGui::Unindent(indent);
                ImGui::PopID();
            }
            ImGui::PopID();
            if (openMenu)
                ImGui::OpenPopup("Object actions");
            if (ImGui::BeginPopup("Object actions"))
            {
                DrawObjectMenu();
                ImGui::EndPopup();
            }
            if (filter.PassFilter("Viewports") &&
                ImGui::TreeNodeEx(PSI_FOLDER_OPEN_ALT "  Viewports", ImGuiTreeNodeFlags_DefaultOpen))
            {
                for (auto const& [i, view] : views)
                {
                    if (i == poseView)
                        continue;
                    if (ImGui::Selectable(Format(PSI_CAMERA "  {}", view.name).c_str(), selected < 0 && focused == i,
                                          ImGuiSelectableFlags_AllowDoubleClick))
                    {
                        animation = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
                        if (animation)
                        {
                            Transform pose;
                            view.ResolveCamera(*scene, pose);
                            views.at(poseView).FrameCamera(pose);
                        }
                        Focus(animation ? poseView : i);
                        inspectorAnimation = animation;
                        Inspect(PropertiesTab::Camera);
                        selected = -1;
                        track = strip = -1;
                    }
                    ImGui::SetItemTooltip("Select this viewport. Double-click to frame its camera in the editor view.");
                }
                ImGui::TreePop();
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
        ImGui::Separator();
        ImGui::TextDisabled("Scene collection    %zu objects", scene->order.size());
        ImGui::End();
    }
    void Workspace::DrawPalette()
    {
        static char search[96]{};
        static int cursor = 0;
        if (palette)
        {
            search[0] = 0;
            cursor = 0;
            ImGui::OpenPopup("Find command");
            palette = false;
        }
        const auto* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos({vp->Pos.x + vp->Size.x * .5f, vp->Pos.y + vp->Size.y * .22f}, ImGuiCond_Appearing,
                                {.5f, 0});
        ImGui::SetNextWindowSize(
            {std::min(vp->WorkSize.x, UI::Pixels(530)), std::min(vp->WorkSize.y * .70f, UI::Pixels(350))});
        if (!ImGui::BeginPopup("Find command"))
            return;
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        {
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            return;
        }
        if (ImGui::IsWindowAppearing())
            ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(-1);
        if (ImGui::InputTextWithHint("##command", "Find command...", search, sizeof(search)))
            cursor = 0;
        ImGui::Separator();
        struct Command
        {
            const char* icon;
            const char* title;
            const char* group;
            bool enabled;
        };
        const Command commands[] = {{PSI_SITEMAP, "Split camera view", "Rendering", !animation},
                                    {PSI_LINK, "Inspect NLA strips", "Animation", !scene->tracks.empty()},
                                    {PSI_LIST_ALT, "Preview source clips", "Animation", !scene->clips.empty()},
                                    {PSI_SCREENSHOT, "Frame selected", "Viewport", true},
                                    {PSI_LIST_ALT, "Close camera view", "Rendering", !animation && panes.children[0]},
                                    {PSI_FOLDER_OPEN_ALT, "Open scene", "File", true},
                                    {PSI_PLUS_SIGN, "Append scene", "File", true},
                                    {PSI_CAMERA, "Render image", "Rendering", true}};
        int matches[IM_ARRAYSIZE(commands)], count = 0;
        for (int i = 0; i < IM_ARRAYSIZE(commands); i++)
            if (commands[i].enabled &&
                (!search[0] || ImStristr(commands[i].title, nullptr, search, nullptr) ||
                 ImStristr(commands[i].group, nullptr, search, nullptr)))
                matches[count++] = i;
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
            --cursor;
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
            ++cursor;
        cursor = std::clamp(cursor, 0, std::max(0, count - 1));
        int execute = count && ImGui::IsKeyPressed(ImGuiKey_Enter) ? matches[cursor] : -1;
        for (int j = 0; j < count; j++)
        {
            int i = matches[j];
            auto const& c = commands[i];
            auto origin = ImGui::GetCursorScreenPos();
            if (ImGui::Selectable(Format("{}   {}", c.icon, c.title).c_str(), j == cursor, 0, {0, UI::Pixels(29)}))
                execute = i;
            ImGui::GetWindowDrawList()->AddText(
                {origin.x + ImGui::GetContentRegionAvail().x - UI::Pixels(85), origin.y + UI::Pixels(2)},
                ImGui::GetColorU32(ImGuiCol_TextDisabled), c.group);
        }
        if (!count)
            ImGui::TextDisabled("No matching commands");
        if (execute >= 0)
        {
            switch (execute)
            {
            case 0:
                SplitView();
                break;
            case 1:
                animation = true;
                Focus(poseView);
                solo = false;
                dirty = true;
                break;
            case 2:
                animation = true;
                Focus(poseView);
                solo = true;
                dirty = true;
                break;
            case 3:
                FrameSelected();
                break;
            case 4:
                CloseView();
                break;
            case 5:
                RequestOpen(window);
                break;
            case 7:
                openRender = true;
                break;
            case 6:
                RequestOpen(window, appendSceneEvent);
                break;
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
} // namespace Editor
