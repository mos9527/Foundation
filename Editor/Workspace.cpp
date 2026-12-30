#include "Workspace.hpp"
#include <Fonts/PlexSansIcon.h>
#include <ImGuizmo.h>
#include <bit>
#include <cmath>
#include <imgui_internal.h>
#include "Style.hpp"
#include "LightingQuality.hpp"

namespace Editor
{
    namespace
    {
        void OverlayMenu(Workspace& workspace)
        {
            if (ImGui::BeginMenu(PSI_MOVE "  Gizmos"))
            {
                ImGui::MenuItem("Transform gizmos", nullptr, &workspace.gizmos);
                ImGui::MenuItem("Skeleton overlay", nullptr, &workspace.bones);
                ImGui::MenuItem("Light gizmos", nullptr, &workspace.showLights);
                ImGui::MenuItem("Camera gizmos", nullptr, &workspace.showCameras);
                ImGui::MenuItem("Lua gizmos", nullptr, &workspace.showScriptGizmos);
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu(PSI_RESIZE_FULL "  Bounds"))
            {
                ImGui::MenuItem("Volume bounds", nullptr, &workspace.showVolumes);
                ImGui::SetItemTooltip("Draw volume bounds and select volumes by clicking inside them");
                ImGui::MenuItem("Light BVH bounds", nullptr, &workspace.showLightBVH);
                if (workspace.bakeMode == BakeMode::Lightmap)
                    ImGui::MenuItem("Reflection probe bounds", nullptr, &workspace.showProbeBounds);
                ImGui::EndMenu();
            }
            if (workspace.bakeMode == BakeMode::APV && ImGui::BeginMenu(PSI_BOLT "  Probe gizmos"))
            {
                ImGui::MenuItem("Bake bounds", nullptr, &workspace.showProbeBounds);
                ImGui::SetItemTooltip("Show diffuse probe volumes and reflection probe boxes.");
                ImGui::MenuItem("Probe spheres", nullptr, &workspace.showProbeSpheres);
                ImGui::MenuItem("Brick grid", nullptr, &workspace.showProbeBricks);
                ImGui::EndMenu();
            }
            ImGui::MenuItem("Floor grid", nullptr, &workspace.showGrid);
            ImGui::MenuItem("Scene statistics", nullptr, &workspace.showSceneStatistics);
        }

        void ViewPlacementMenu(Workspace& workspace)
        {
            bool enabled = workspace.CanAlignSelectedToView();
            if (ImGui::MenuItem("Align Selected to View", nullptr, false, enabled))
                workspace.AlignSelectedToView();
            if (ImGui::MenuItem("Move to View", nullptr, false, enabled))
                workspace.AlignSelectedToView(true);
            ImGui::SetItemTooltip("Move the active pivot to the camera without rotating the selection.");
        }

        Transform LocalViewPose(SceneData const& scene, int id, Transform const& pose)
        {
            auto& node = scene.nodes[id];
            auto local = pose.Matrix();
            if (node.parent >= 0)
                local = inverse(scene.nodes[node.parent].world) * local;
            // Keep the existing signed scale when extracting rotation under a mirrored transform.
            auto result = Transform::FromMatrix(glm::scale(local, sign(node.pose.scale)));
            result.scale = node.pose.scale;
            return result;
        }

        void RenderButton(Workspace& workspace, int view)
        {
            ImGui::BeginDisabled(!workspace.CanRenderImage(view));
            if (ImGui::Button(PSI_CAMERA "##Render", {ImGui::GetFrameHeight(), ImGui::GetFrameHeight()}))
                workspace.StartImageRender(view);
            ImGui::EndDisabled();
            ImGui::SetItemTooltip("Render %s", workspace.View(view).name.c_str());
        }

        void ViewportToolbar(Workspace& workspace)
        {
            auto& view = workspace.views.at(workspace.focused);
            const float side = ImGui::GetFrameHeight();
            const float gap = UI::Pixels(2);
            const float right = ImGui::GetWindowWidth() - ImGui::GetStyle().ItemSpacing.x;
            const float available = right - ImGui::GetCursorPosX();
            const float pickerWidth = UI::Pixels(152);
            const float renderWidth = side;
            const float bakeWidth = ImGui::CalcTextSize(PSI_BOLT "  Bake").x + 2 * ImGui::GetStyle().FramePadding.x;
            const float modeWidth = ImGui::CalcTextSize("Lightmap").x + side + 2 * ImGui::GetStyle().FramePadding.x;
            const float bakeTools = workspace.game ? 0.f : modeWidth + bakeWidth + side + 3 * gap;
            if (available < side)
                return;
            // Keep the stats shortcut alongside the overflow menu even in a narrow dock.
            float width = side;
            auto reserve = [&](float extra)
            {
                if (available < width + extra)
                    return false;
                width += extra;
                return true;
            };
            const bool showStats = reserve(side + gap);
            const bool showRender = reserve(renderWidth + gap);
            const bool showBake = !workspace.game && reserve(bakeTools);
            const bool showPicker = reserve(pickerWidth + gap);
            const bool showTools = reserve(2 * (side + gap));
            ImGui::SetCursorPosX(right - width);
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {gap, ImGui::GetStyle().ItemSpacing.y});
            if (showBake)
            {
                ImGui::SetNextItemWidth(modeWidth);
                workspace.DrawBakeMode();
                const bool probes = workspace.bakeMode == BakeMode::APV;
                const bool probeBusy = workspace.probeBake.Active() || workspace.requestProbeBake;
                const bool busy = probeBusy || workspace.lightmapJob;
                const bool ready = probes ? workspace.CanBakeProbes() : workspace.CanBakeLightmap();
                ImGui::BeginDisabled(!busy && !ready);
                auto progress = workspace.lightmapJob ? workspace.LightmapProgress().fraction :
                                probeBusy ? workspace.probeBake.Progress() : -1.f;
                auto label = !busy ? String(PSI_BOLT "  Bake###Bake") :
                    progress < 0 ? String(PSI_STOP "  Stop###Bake") :
                    Format(PSI_STOP "  {}%###Bake", UI::Progress{0, progress}.Percent());
                if (ImGui::Button(label.c_str(), {bakeWidth, side}))
                {
                    if (busy)
                    {
                        workspace.CancelLightmap();
                        workspace.requestProbeBake = false;
                        workspace.CancelProbeBake();
                    }
                    else if (probes)
                        workspace.RequestProbeBake();
                    else
                        workspace.RequestLightmap();
                }
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("%s", busy ? "Cancel bake" : !ready ? "Open settings to check bake requirements" :
                        probes ? "Bake all visible probe volumes into one field" : "Bake the scene for Lightmap and Unlit modes");
                if (ImGui::Button(PSI_COG "##BakeSettings", {side, side}))
                    workspace.OpenBakeSettings();
                ImGui::SetItemTooltip("%s", probes ? "Diffuse probe settings" : "Lightmapper settings");
            }
            if (showRender)
                RenderButton(workspace, workspace.focused);
            if (showPicker)
            {
                ImGui::SetNextItemWidth(pickerWidth);
                ResolutionCombo(view);
            }
            auto toggle = [&](const char* icon, const char* label, bool& enabled)
            {
                if (UI::ToolbarTab(icon, enabled, {side, side}))
                    enabled = !enabled;
                ImGui::SetItemTooltip("%s (%s)", label, enabled ? "on" : "off");
            };
            if (showTools)
            {
                toggle(PSI_MOVE, "Transform gizmos", workspace.gizmos);
                toggle(PSI_617, "Floor grid", workspace.showGrid);
            }
            if (showStats)
                toggle(PSI_DASHBOARD, "Scene statistics", workspace.showSceneStatistics);
            if (ImGui::Button(PSI_EYE_OPEN, {side, side}))
                ImGui::OpenPopup("Viewport controls");
            ImGui::SetItemTooltip("Viewport controls and gizmos");
            ImGui::PopStyleVar();
            if (ImGui::BeginPopup("Viewport controls"))
            {
                if (!showBake && !workspace.game)
                {
                    ImGui::SetNextItemWidth(UI::Pixels(160));
                    workspace.DrawBakeMode();
                    const bool probes = workspace.bakeMode == BakeMode::APV;
                    if (workspace.probeBake.Active() || workspace.requestProbeBake || workspace.lightmapJob)
                    {
                        if (ImGui::MenuItem("Cancel bake"))
                        {
                            workspace.CancelLightmap();
                            workspace.requestProbeBake = false;
                            workspace.CancelProbeBake();
                        }
                    }
                    else if (ImGui::MenuItem(probes ? "Bake diffuse probes" : "Bake lightmap", nullptr, false,
                                             probes ? workspace.CanBakeProbes() : workspace.CanBakeLightmap()))
                    {
                        if (probes) workspace.RequestProbeBake();
                        else workspace.RequestLightmap();
                    }
                    if (ImGui::MenuItem(probes ? "Diffuse probes..." : "Lightmapper..."))
                        workspace.OpenBakeSettings();
                }
                if (!showRender && ImGui::MenuItem("Render", nullptr, false, workspace.CanRenderImage(workspace.focused)))
                    workspace.StartImageRender(workspace.focused);
                if (!showPicker)
                {
                    ImGui::SetNextItemWidth(pickerWidth);
                    ResolutionCombo(view);
                    ImGui::Separator();
                }
                OverlayMenu(workspace);
                ImGui::EndPopup();
            }
        }
    } // namespace

    void Workspace::CameraEdited(int camera, CameraView* orbit, bool lensOnly)
    {
        if (camera >= 0)
            Edited("Edit Camera", Fields(Section::Cameras));
        else if (orbit && lensOnly)
            orbit->documentOrbitLens.reset();
        auto invalidate = [&](CameraView& view)
        {
            if ((camera >= 0 ? view.sceneCamera == camera : &view == orbit) &&
                (!lensOnly || view.pipeline == Pipeline::Progressive))
                view.reset = true;
        };
        for (auto& [id, view] : views) invalidate(view);
        if (game) invalidate(game->view);
    }

    void Workspace::ChooseProjectFolder()
    {
        if (choosingFolder)
            return;
        choosingFolder = true;
        auto props = SDL_CreateProperties();
        SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, window);
        SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, "Choose a folder to open or create a Foundation project");
        SDL_ShowFileDialogWithProperties(SDL_FILEDIALOG_OPENFOLDER,
            [](void* generation, char const* const* paths, int)
            {
                SDL_Event e{};
                e.type = SDL_EVENT_USER;
                e.user.code = paths ? projectFolderEvent : projectFolderFailedEvent;
                e.user.data1 = paths ? (*paths ? SDL_strdup(*paths) : nullptr) : SDL_strdup(SDL_GetError());
                e.user.data2 = generation;
                if (!SDL_PushEvent(&e))
                    SDL_free(e.user.data1);
            }, reinterpret_cast<void*>(uintptr_t(documentGeneration)), props);
        SDL_DestroyProperties(props);
    }

    void Workspace::DrawProjectChooser()
    {
        auto* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, {.5f, .5f});
        ImGui::SetNextWindowSize({std::min(UI::Pixels(500), vp->WorkSize.x * .94f), 0});
        if (ImGui::Begin("Foundation Editor", nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking |
                          ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove))
        {
            ImGui::TextWrapped("Choose a project folder or open a .fndoc file. A folder without a document will get a new project with Assets and Library.");
            if (!pendingImports.empty())
                ImGui::TextDisabled("%zu files waiting to import", pendingImports.size());
            if (!error.empty())
                ImGui::TextWrapped("%s", error.c_str());
            ImGui::Spacing();
            ImGui::BeginDisabled(choosingFolder);
            if (ImGui::Button("Choose folder..."))
                ChooseProjectFolder();
            ImGui::SameLine();
            if (ImGui::Button("Open document..."))
                RequestOpen(window);
            ImGui::SameLine();
            if (ImGui::Button("Quit"))
                running = false;
            ImGui::EndDisabled();
        }
        ImGui::End();
    }

    void RequestOpen(SDL_Window* window, FileEvent event, const char* directory)
    {
        static const SDL_DialogFileFilter documents{"Foundation project", "fndoc"},
            scenes{"Foundation and glTF scenes", "fndoc;fscn;gltf;glb"},
            hdri{"Radiance HDR images", "hdr"};
        static const SDL_DialogFileFilter volumes{"NanoVDB density grids", "nvdb;nanovdb"};
        static const SDL_DialogFileFilter scripts{"Lua package entry", "lua"};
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
            event == openSceneEvent         ? &documents
                : event == openScriptEvent   ? &scripts
                : event == environmentPathEvent ? &hdri
                : event == importVolumeEvent ? &volumes
                                             : &scenes,
            1, directory, false);
    }
    int Workspace::AddNode(String name, mat4 const* world)
    {
        const int selected = selection.PrimaryNode();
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
        SelectNode(index);
        Edited("Add Object", allFields);
        return index;
    }
    void Workspace::AddCamera()
    {
        Transform pose;
        auto camera = views.at(focused).ResolveCamera(*scene, pose);
        auto world = pose.Matrix();
        camera.node = AddNode(Format("Camera {}", scene->cameras.size() + 1), &world);
        scene->cameras.push_back(camera);
        editLabel = "Add Camera";
    }
    void Workspace::AddLight(uint32_t type)
    {
        auto const& v = views.at(focused);
        Transform pose;
        v.ResolveCamera(*scene, pose);
        mat4 world = pose.Matrix();
        world[3] -= world[2] * std::max(.5f, v.distance);
        int node = AddNode(Format("{} light", lightNames[type]), &world);
        SceneLight light{.node = node};
        light.light.color = {1, .92f, .78f};
        light.light.power = type == kGSLightTypeDirectional ? 1.f : 10.f;
        light.SetType(type);
        scene->lights.push_back(light);
        editLabel = "Add Light";
    }
    void Workspace::CancelPicks()
    {
        for (auto& [id, view] : views)
            view.CancelPick();
    }
    void Workspace::SelectNode(int node)
    {
        selection.Replace({HierarchyRow::Node, node});
        InspectSelection();
    }

    void Workspace::ApplyViewportPick(int node, PickMode mode)
    {
        auto primary = selection.primary;
        selection.PickNode(node, mode);
        if (mode != PickMode::Toggle || selection.primary != primary)
            InspectSelection();
        else
            CancelPicks();
    }

    void Workspace::InspectSelection(bool frame)
    {
        objectPicker.Cancel();
        CancelPicks();
        activeMaterial = -1;
        track = strip = -1;
        if (selection.primary.kind == HierarchyRow::Viewport)
        {
            if (frame)
            {
                ShowGameTab(false);
                views.at(selection.primary.index).shown = true;
            }
            Focus(selection.primary.index);
            Inspect(PropertiesTab::Camera);
        }
        else
        {
            if (int probe = scene->ProbeIndex(selection.PrimaryNode()); probe >= 0)
                selectedProbe = size_t(probe);
            Inspect(selection.PrimaryNode() >= 0 ? PropertiesTab::Object : PropertiesTab::Render);
            if (frame && selection.PrimaryNode() >= 0)
                FrameSelected();
        }
    }

    void Workspace::SetRowVisibility(HierarchyRow row, bool shown)
    {
        if (row.kind == HierarchyRow::Node)
        {
            selection.ForVisibilityTargets(row, [&](int node) { scene->nodes[node].visible = shown; });
            Edited("Set Visibility", Fields(Section::Nodes));
        }
        else
        {
            selection.ForVisibilityTargets(row, [&](int id)
            {
                auto& view = views.at(id);
                view.shown = shown;
                view.reset = true;
                view.CancelPick();
                view.pressedGizmoNode = -1;
                view.drag = ViewportDrag::None;
            });
        }
    }

    void Workspace::DeleteSelected()
    {
        if (game || selection.PrimaryNode() < 0)
            return;
        auto selected = selection.Nodes();
        Vector<GeometryHandle> removedGeometry(GLOBAL_ALLOC);
        Vector<TextureHandle> removedDensity(GLOBAL_ALLOC);
        auto cameraMap = scene->DeleteSubtrees(selected, removedGeometry, removedDensity);
        scene->gpu->Retire(std::move(removedGeometry), std::move(removedDensity));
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
        SelectNode(-1);
        Edited(selected.size() > 1 ? "Delete Selection" : "Delete Subtree", allFields);
    }
    void Workspace::DrawSceneContextMenu(bool picking)
    {
        if (!game)
        {
            ImGui::BeginDisabled(picking);
            DrawAddMenu();
            ImGui::EndDisabled();
        }
        if (picking)
        {
            ImGui::TextDisabled("Picking object...");
            return;
        }
        const int selected = selection.PrimaryNode();
        if (selected < 0)
        {
            if (game)
                ImGui::TextDisabled("No object selected");
            return;
        }
        bool multiple = selection.MultipleNodes();
        if (!game)
            ImGui::Separator();
        ImGui::TextDisabled("%s", multiple ? "(multiple selection)" : scene->nodes[selected].name.c_str());
        ImGui::Separator();
        if (ImGui::MenuItem("Frame Selected", "F"))
            FrameSelected();
        ViewPlacementMenu(*this);
        if (game)
            return;
        if (ImGui::BeginMenu("Set Origin"))
        {
            auto included = [&](auto const& item) { return selection.ContainsNode(item.node); };
            bool geometry = std::ranges::any_of(scene->instances, included) ||
                std::ranges::any_of(scene->volumes, included);
            bool world = std::ranges::any_of(selection.rows, [&](auto row)
            {
                return row.kind == HierarchyRow::Node && determinant(mat3(scene->nodes[row.index].world)) != 0;
            });
            if (ImGui::MenuItem("Geometry Center", nullptr, false, geometry) && selection.SetOrigins(*scene, true))
                Edited("Set Origin", Fields(Section::Nodes));
            if (ImGui::MenuItem("World Origin", nullptr, false, world) && selection.SetOrigins(*scene, false))
                Edited("Set Origin", Fields(Section::Nodes));
            ImGui::EndMenu();
        }
        auto camera = std::find_if(scene->cameras.begin(), scene->cameras.end(),
                                   [&](SceneCamera const& c) { return c.node == selected; });
        if (!multiple && camera != scene->cameras.end() && ImGui::BeginMenu("Align View"))
        {
            auto& view = views.at(focused);
            auto& node = scene->nodes[selected];
            bool validPose = determinant(mat3(node.world)) != 0;
            if (ImGui::MenuItem("Editor Orbit to Camera", nullptr, false, validPose))
            {
                view.BindCamera(int(camera - scene->cameras.begin()));
                view.BeginNavigation(*scene);
            }
            if (ImGui::MenuItem("Camera to Editor Orbit", nullptr, false, validPose))
            {
                BeginTransform(selected, "Align Camera");
                scene->nodes[selected].AlignPose(LocalViewPose(*scene, selected, view.OrbitPose()));
            }
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Delete", "Del"))
            DeleteSelected();
        ImGui::SetItemTooltip("Delete selected objects and their descendants");
    }
    bool Workspace::CanTransformGroup(bool scale) const
    {
        for (auto [kind, i] : selection.rows)
            if (kind == HierarchyRow::Node &&
                (determinant(mat3(scene->nodes[i].world)) == 0 || (game && scale && game->session.HasBody(i))))
                return false;
        return true;
    }

    void Workspace::TransformGroup(mat4 const& delta, char const* label, bool gizmo)
    {
        bool scale = gizmo && operation == 2;
        auto body = [&](int i) { return game && game->session.HasBody(i); };
        selection.ForTransformRoots(*scene, body, [&](int i)
        {
            auto pose = selection.TransformRoot(*scene, i, delta, scale, body(i));
            if (game)
            {
                String diagnostic;
                if (body(i))
                    game->session.SetBodyPose(i, {pose.position, pose.rotation}, diagnostic);
                else
                    game->session.SetLocalPose(i, pose, diagnostic);
                if (!diagnostic.empty())
                    error = std::move(diagnostic);
                return;
            }
            BeginTransform(i, label, gizmo);
            auto& node = scene->nodes[i];
            node.AlignPose(pose);
            if (scale)
            {
                auto factor = pose.scale / node.pose.scale;
                node.rest.scale *= factor;
                node.animationScaleFactor *= factor;
            }
        });
    }

    bool Workspace::CanAlignSelectedToView() const
    {
        const int selected = selection.PrimaryNode();
        if ((game && still) || selected < 0 || !CanTransformGroup(false))
            return false;
        int parent = scene->nodes[selected].parent;
        if (parent >= 0 && determinant(mat3(scene->nodes[parent].world)) == 0) return false;
        int camera = (GameTab() ? game->view : views.at(focused)).sceneCamera;
        return camera < 0 || determinant(mat3(scene->nodes[scene->cameras[camera].node].world)) != 0;
    }
    void Workspace::AlignSelectedToView(bool keepRotation)
    {
        if (!CanAlignSelectedToView())
            return;
        Transform pose;
        View(ActiveView()).ResolveCamera(*scene, pose);
        int selected = selection.PrimaryNode();
        if (keepRotation || selection.MultipleNodes())
        {
            TransformGroup(selection.Alignment(*scene, selected, pose, keepRotation),
                           keepRotation ? "Move to View" : "Align Selection");
            return;
        }
        if (game)
        {
            String diagnostic;
            if (game->session.HasBody(selected))
                game->session.SetBodyPose(selected, {pose.position, pose.rotation}, diagnostic);
            else
                game->session.SetLocalPose(selected, LocalViewPose(*scene, selected, pose), diagnostic);
            if (!diagnostic.empty()) error = std::move(diagnostic);
            return;
        }
        BeginTransform(selected, "Align Object");
        scene->nodes[selected].AlignPose(LocalViewPose(*scene, selected, pose));
    }
    void Workspace::FrameSelected(bool allViews)
    {
        const int selected = selection.PrimaryNode();
        if (!scene)
            return;
        if (selected >= 0 && !selection.MultipleNodes())
            for (auto const& camera : scene->cameras)
                if (camera.node == selected)
                {
                    auto pose = Transform::FromMatrix(scene->nodes[selected].world);
                    for (auto& [id, view] : views)
                        if (id == focused || allViews)
                            view.FrameCamera(pose);
                    return;
                }
        auto bounds = selection.FrameBounds(*scene);
        if (!bounds.IsValid())
            return;
        for (auto& [i, v] : views)
            if (i == focused || allViews)
            {
                v.sceneCamera = -1;
                v.target = (bounds.min + bounds.max) * .5f;
                v.distance = std::max(.25f, length(bounds.max - bounds.min) * 1.25f);
                v.orthoHalfHeight = v.distance * std::tan(radians(v.fov) * .5f);
                v.reset = true;
            }
    }
    void Workspace::DrawAsyncComputeToggle(bool menu)
    {
        constexpr const char* label = "Async Compute";
        const bool supported = device->GetCapabilities().dedicatedCompute;
        ImGui::BeginDisabled(!supported);
        const bool changed = menu ? ImGui::MenuItem(label, nullptr, &asyncCompute)
                                  : ImGui::Checkbox(label, &asyncCompute);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", supported
                ? "Use a separate compute queue for all views. Switching rebuilds their graphs and resets profiling history."
                : "This device has no separate compute queue.");
        if (!changed)
            return;
        auto invalidate = [](CameraView& view)
        {
            view.profilePaused = false;
            view.rebuild = true;
        };
        for (auto& [id, view] : views)
            invalidate(view);
        if (game)
            invalidate(game->view);
    }

    void Workspace::Draw(double elapsed)
    {
        editingLens = nullptr;
        ImGuizmo::BeginFrame();
        if (objectPicker.ticket &&
            (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsMouseClicked(ImGuiMouseButton_Right) ||
             ImGui::GetIO().AppFocusLost || objectPicker.document != documentGeneration || !DocumentReady() || still))
        {
            objectPicker.cancelFrame = ImGui::GetFrameCount();
            objectPicker.Cancel();
        }
        if (game && ImGui::IsKeyChordPressed(ImGuiMod_Shift | ImGuiKey_F5))
            StopPlay();
        bool startPlay = !ImGui::GetIO().WantTextInput && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) &&
            ImGui::IsKeyChordPressed(ImGuiKey_F5);
        DocumentShortcuts();
        if (!GameTab() && !ImGui::GetIO().WantTextInput && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
        {
            if (!game && ImGui::IsKeyPressed(ImGuiKey_F3))
                palette = true;
            bool canvasFocused = false;
            for (auto& [id, package] : scripts.Packages())
                for (auto& panel : package->Panels())
                    canvasFocused |= panel.open && panel.immediate &&
                        (panel.mount != PanelMount::Timeline || timelineOpen) && panel.ui.HasKeyboardFocus();
            if (!canvasFocused)
            {
                if (ImGui::IsKeyPressed(ImGuiKey_F))
                    FrameSelected();
                if (!game && !ImGui::IsAnyItemActive() && ImGui::IsKeyPressed(ImGuiKey_Delete, false))
                    DeleteSelected();
                if (ImGui::IsKeyPressed(ImGuiKey_G))
                    operation = 0;
                if (ImGui::IsKeyPressed(ImGuiKey_R))
                    operation = 1;
                if (ImGui::IsKeyPressed(ImGuiKey_Q))
                    operation = 2;
                if (!game && !still && !ImGui::IsAnyItemActive() && ImGui::IsKeyPressed(ImGuiKey_Space, false) &&
                    ScriptState().transport)
                {
                    auto state = PreviewTransport();
                    state.playing = !state.playing;
                    ApplyTransport(state);
                }
            }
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
                DrawDocumentMenu("File");
                ImGui::Separator();
                if (ImGui::MenuItem("Open or create project folder..."))
                    ChooseProjectFolder();
                if (ImGui::MenuItem("Open project document..."))
                    RequestOpen(window);
                if (ImGui::MenuItem("Import assets...", nullptr, false, DocumentReady()))
                    ChooseAssets();
                if (ImGui::MenuItem("Append scene..."))
                    RequestOpen(window, appendSceneEvent);
                if (ImGui::MenuItem("Import volume..."))
                    RequestOpen(window, importVolumeEvent);
                ImGui::Separator();
                if (ImGui::MenuItem("Open Lua package..."))
                    RequestOpen(window, openScriptEvent, app->ResolveRelativePathBase("Data/Editor/Packages").c_str());
                if (ImGui::BeginMenu("Reload Lua package", !scripts.Packages().empty()))
                {
                    for (auto& [id, package] : scripts.Packages())
                    {
                        ImGui::PushID(int(id));
                        if (ImGui::MenuItem(package->ScopeName().c_str()))
                            LoadScript(package->Entry(), id);
                        ImGui::SetItemTooltip("%s", package->Entry().c_str());
                        ImGui::PopID();
                    }
                    ImGui::EndMenu();
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Quit"))
                    running = false;
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Render"))
            {
                if (ImGui::MenuItem("Render image", nullptr, false, CanRenderImage(ActiveView())))
                    StartImageRender(ActiveView());
                const bool modeLocked = BakeModeLocked();
                if (ImGui::MenuItem("Diffuse probes...", nullptr, showProbes,
                                    !game && (!modeLocked || bakeMode == BakeMode::APV)))
                {
                    if (showProbes) showProbes = false;
                    else { SetBakeMode(BakeMode::APV); OpenBakeSettings(); }
                }
                if (ImGui::MenuItem("Lightmapper...", nullptr, showLightmapper,
                                    !game && (!modeLocked || bakeMode != BakeMode::APV)))
                {
                    if (showLightmapper) showLightmapper = false;
                    else
                    {
                        if (bakeMode == BakeMode::APV) SetBakeMode(BakeMode::Lightmap);
                        OpenBakeSettings();
                    }
                }
                ImGui::Separator();
                const bool canDisableVSync = vsyncOffMode != RHISwapchainPresentMode::Fifo;
                if (ImGui::MenuItem("VSync", nullptr, vsync || !canDisableVSync, canDisableVSync))
                {
                    vsync = !vsync;
                    resize = true;
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
                {
                    if (!canDisableVSync)
                        ImGui::SetTooltip("This display only supports synchronized presentation.");
                    else if (vsyncOffMode == RHISwapchainPresentMode::Mailbox)
                        ImGui::SetTooltip("Disable to render ahead using Mailbox. Display updates stay synchronized.");
                    else
                        ImGui::SetTooltip("Sync Edit and Game to the display refresh rate. Disabling may cause tearing.");
                }
                DrawAsyncComputeToggle(true);
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Edit", !game))
            {
                DrawDocumentMenu("Edit");
                ImGui::Separator();
                if (ImGui::MenuItem("Find command", "F3"))
                    palette = true;
                if (ImGui::MenuItem("Delete Selected", "Del", false, selection.PrimaryNode() >= 0))
                    DeleteSelected();
                ImGui::SetItemTooltip("Delete selected objects and their descendants");
                ImGui::EndMenu();
            }
            ImGui::BeginDisabled(bool(game));
            DrawAddMenu();
            ImGui::EndDisabled();
            if (ImGui::BeginMenu("View", !GameTab()))
            {
                if (ImGui::MenuItem("Split camera view"))
                    SplitView();
                if (ImGui::MenuItem("Close camera view", nullptr, false, panes.children[0] != nullptr))
                    CloseView();
                ImGui::Separator();
                OverlayMenu(*this);
                ImGui::Separator();
                if (ImGui::MenuItem("Frame selected", "F"))
                    FrameSelected();
                ViewPlacementMenu(*this);
                ImGui::EndMenu();
            }
            ImGui::Separator();
            if (ImGui::BeginMenu("Window"))
            {
                const char* panels[] = {"Render Graph", "Profiler", "Memory", "Console"};
                if (ImGui::MenuItem("Assets")) ImGui::SetWindowFocus("Assets");
                if (ImGui::MenuItem("Timeline"))
                    timelineOpen = focusTimeline = true;
                for (int i = 0; i < IM_ARRAYSIZE(panels); ++i)
                    if (ImGui::MenuItem(panels[i]))
                    {
                        graphTab = i;
                        if (i == 0)
                            graphResources = false;
                        ImGui::SetWindowFocus("Render graph###Analysis");
                    }
                for (auto& [id, package] : scripts.Packages())
                {
                    if (std::ranges::none_of(package->Panels(),
                                             [](const auto& p) { return p.mount == PanelMount::Window; }))
                        continue;
                    ImGui::Separator();
                    ImGui::PushID(int(id));
                    for (auto& panel : package->Panels())
                    {
                        if (panel.mount != PanelMount::Window)
                            continue;
                        ImGui::PushID(panel.id.c_str());
                        ImGui::MenuItem(panel.title.c_str(), nullptr, &panel.open);
                        ImGui::PopID();
                    }
                    ImGui::PopID();
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Reset workspace layout"))
                    resetLayout = true;
                ImGui::EndMenu();
            }
            if (UI::ToolbarTab(PSI_SITEMAP "  Edit", !GameTab()))
                ShowGameTab(false);
            ImGui::BeginDisabled(!game && !CanStartPlay());
            startPlay |= UI::ToolbarTab(PSI_PLAY "  Game", GameTab());
            ImGui::EndDisabled();
            if (game && !GameTab() && DrawPlayControls())
                StopPlay();
            if (ImGui::GetWindowWidth() > UI::Pixels(860))
            {
                ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowWidth() * .52f));
                ImGui::TextDisabled(PSI_FILE_ALT "  %s%s", scene->name.c_str(),
                                    history.Modified() || editFields ? " *" : "");
            }
            ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 10, ImGui::GetWindowWidth() - UI::Pixels(172)));
            if (ImGui::MenuItem("Find command   F3", nullptr, false, !game))
                palette = true;
            ImGui::EndMainMenuBar();
        }
        ImGui::PopStyleVar();
        if (startPlay)
        {
            if (game)
                ShowGameTab(true);
            else
                StartPlay();
        }
        if (!game)
        {
            DrawPalette();
            DrawAddPopup();
            if (focusBakeSettings && (showProbes || showLightmapper))
            {
                ImGui::SetNextWindowCollapsed(false);
                ImGui::SetNextWindowFocus();
                focusBakeSettings = false;
            }
            if (showProbes) DrawProbes();
            if (showLightmapper) DrawLightmapper();
        }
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
            ImGui::DockBuilderDockWindow("Assets", bottom);
            ImGui::DockBuilderDockWindow("Timeline", bottom);
            ImGui::DockBuilderFinish(dock);
        }
        ImGui::DockSpaceOverViewport(dock, vp);
        // During Play, inspect the completed physics tick drawn by the viewports this frame.
        bool inspectAfterTick = bool(game);
        auto drawProperties = [&]
        {
            DrawScriptPanels();
            DrawHierarchy();
            if (timelineOpen)
                DrawTimeline();
            DrawInspector();
        };
        if (!inspectAfterTick)
            drawProperties();
        // A closed panel, switched tab or removed row stops renewing its viewport request.
        if (objectPicker.ticket && objectPicker.frame != ImGui::GetFrameCount())
            objectPicker.Cancel();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        if (game && std::exchange(game->focusOnOpen, false))
            ImGui::SetNextWindowFocus();
        bool visible = UI::BeginPanel("Viewports", ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar(); // Keep standard padding inside camera and overlay menus.
        bool drawGameTab = GameTab();
        if (game)
            DrawGame(elapsed, visible && drawGameTab);
        if (visible && !drawGameTab)
        {
            if (ImGui::BeginMenuBar())
            {
                ImGui::TextUnformatted(PSI_LIST_ALT "  Viewports");
                ImGui::Separator();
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
                        ImGui::MenuItem("Auto-sync all views", nullptr, &autoSyncCameras);
                        ImGui::Separator();
                        auto const& source = views.at(focused);
                        for (auto& [id, dest] : views)
                            if (id != focused &&
                                ImGui::MenuItem(dest.name.c_str(), nullptr, false, !autoSyncCameras))
                            {
                                CameraFraming framing = source;
                                framing.projection = source.EffectiveProjection(framing.projection);
                                dest.SyncFraming(framing, true);
                            }
                        ImGui::EndMenu();
                    }
                }
                ViewportToolbar(*this);
                ImGui::EndMenuBar();
            }
            if (loads.empty() || !scene->order.empty())
            {
                if (PaneShown(panes))
                    DrawPanes(panes, ImGui::GetCursorScreenPos(), ImGui::GetContentRegionAvail());
                else
                    ImGui::TextDisabled("All viewports are hidden. Use the eyes in Hierarchy to show them.");
            }
        }
        ImGui::End();
        SyncSplitCameras();
        if (inspectAfterTick)
            drawProperties();
        DrawGraph();
        DrawAssets();
        // Newly docked siblings also request focus on their first frame.
        if (std::exchange(focusTimeline, false) && timelineOpen)
            ImGui::SetWindowFocus("Timeline");
        if (!error.empty() && !ImGui::IsPopupOpen("Editor error"))
            ImGui::OpenPopup("Editor error");
        ImGui::SetNextWindowSize({std::min(UI::Pixels(480), vp->WorkSize.x * .9f), 0});
        if (ImGui::BeginPopupModal("Editor error", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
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
        auto* pane = panes.Find(focused, parent);
        auto const& source = views.at(focused);
        int id = nextView++;
        auto& copy = views[id];
        static_cast<CameraSettings&>(copy) = source;
        if (game) game->savedViews.emplace(id, game->savedViews.at(focused));
        copy.name = Format("Camera {}", id);
        pane->sideBySide = source.viewportExtent.x >= source.viewportExtent.y;
        pane->children[0] = ConstructUnique<CameraPane>(GLOBAL_ALLOC);
        pane->children[0]->view = focused;
        pane->children[1] = ConstructUnique<CameraPane>(GLOBAL_ALLOC);
        pane->children[1]->view = id;
        Focus(id);
    }
    void Workspace::SyncSplitCameras()
    {
        if (!autoSyncCameras || !panes.children[0])
        {
            syncedFraming.reset();
            return;
        }

        // A hovered pane can zoom and a pinned inspector can change a lens without taking focus.
        // On first sync, or if multiple cameras changed this frame, prefer the focused render pane.
        CameraView const* source = nullptr;
        for (auto const& [id, view] : views)
            if ((!syncedFraming || view != *syncedFraming) && (!source || id == focused))
                source = &view;
        if (!source)
            return;

        for (auto& [id, view] : views)
            if (&view != source)
                view.SyncFraming(*source, !syncedFraming || source->reset);
        syncedFraming = *source;
    }
    void Workspace::CloseView()
    {
        CameraPane* parent{};
        auto* pane = panes.Find(focused, parent);
        if (!parent)
            return;
        int closed = focused;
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
        auto oldPrimary = selection.primary;
        selection.Remove({HierarchyRow::Viewport, closed});
        if (oldPrimary != selection.primary)
            InspectSelection();
    }
    bool Workspace::PaneShown(CameraPane const& pane) const
    {
        if (!pane.children[0])
            return views.at(pane.view).shown;
        return PaneShown(*pane.children[0]) || PaneShown(*pane.children[1]);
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
        for (int side = 0; side < 2; ++side)
            if (!PaneShown(*pane.children[side]))
            {
                DrawPanes(*pane.children[1 - side], origin, size);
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
    void Workspace::ViewportStatistics::Update(GPUScene const& scene, Span<const uint32_t> mask)
    {
        selected = {};
        selectedMaterials = selectedHair = selectedSubsurface = 0;
        auto const geometryStatus = scene.QuerySceneGeometryStats(geometry);
        auto const materialStatus = scene.QuerySceneMaterialStats(materials);
        if (geometryStatus != GPUScene::Result::Ready || materialStatus != GPUScene::Result::Ready || mask.empty())
            return;

        // Reuse the outline mask once per frame across all views. Count placements in
        // the primitive totals, but only count shared resources and materials once.
        materialSeen.assign(materials.materialCount, 0);
        geometrySeen.clear();
        for (uint32_t word = 0; word < mask.size(); ++word)
        {
            for (uint32_t bits = mask[word]; bits; bits &= bits - 1)
            {
                uint32_t i = word * 32u + std::countr_zero(bits);
                auto inst = scene.GetInstance(i);
                ++selected.instanceCount;
                selected.AddPrimitives(scene.GetInstancePrimitiveCounts(i));
                if (inst.resourceIndex >= geometrySeen.size())
                    geometrySeen.resize(size_t(inst.resourceIndex) + 1);
                if (!geometrySeen[inst.resourceIndex])
                {
                    geometrySeen[inst.resourceIndex] = 1;
                    if ((inst.type & kGSInstanceTypeMask) == kGSInstanceTypeCurve)
                        ++selected.curveCount;
                    else
                        ++selected.meshCount;
                }
                if (inst.materialIndex < materialSeen.size() && !materialSeen[inst.materialIndex])
                {
                    materialSeen[inst.materialIndex] = 1;
                    ++selectedMaterials;
                    auto material = scene.GetMaterial(inst.materialIndex);
                    selectedHair += material.shaderBlockID == kMaterialShaderBlockHair;
                    selectedSubsurface += material.CanScatterSubsurface();
                }
            }
        }
    }

    static float FrameTimeMS()
    {
        float fps = ImGui::GetIO().Framerate;
        return fps > 0 ? 1000.f / fps : 0.f;
    }

    void Workspace::ViewportStatistics::Draw(ImDrawList* dl, ImVec2 origin, ImVec2 size, const CameraView& view) const
    {
        struct Row
        {
            const char* label;
            uint64_t selection, total;
            bool optional{};
            String selectionText{}, totalText{};
        };
        Row rows[] = {
            {"Instances", selected.instanceCount, geometry.instanceCount},
            {"Meshes", selected.meshCount, geometry.meshCount},
            {"Vertices", selected.vertexCount, geometry.vertexCount},
            {"Triangles", selected.triangleCount, geometry.triangleCount},
            {"Curve sets", selected.curveCount, geometry.curveCount, true},
            {"Segments", selected.curveSegmentCount, geometry.curveSegmentCount, true},
            {"Endpoints", selected.curveEndpointCount, geometry.curveEndpointCount, true},
            {"Materials", selectedMaterials, materials.referencedMaterialCount},
            {"Hair", selectedHair, materials.shaderBlockCounts[kMaterialShaderBlockHair], true},
            {"Subsurface", selectedSubsurface, materials.subsurfaceCount, true},
        };
        const float line = ImGui::GetTextLineHeight() + UI::Pixels(2);
        const float gap = UI::Pixels(9);
        const float x = origin.x + UI::Pixels(46);
        float y = origin.y + UI::Pixels(11);
        const float right = origin.x + size.x - gap - UI::Pixels(85);
        const float bottom = origin.y + size.y - gap;
        auto width = [](const char* text) { return ImGui::CalcTextSize(text).x; };
        float labels = 0, leftWidth = width("Selected"), rightWidth = width("Total");
        for (auto& row : rows)
        {
            if (row.optional && !row.total)
                continue;
            row.selectionText = Format("{}", fmt::group_digits(row.selection));
            row.totalText = Format("{}", fmt::group_digits(row.total));
            labels = std::max(labels, width(row.label));
            leftWidth = std::max(leftWidth, width(row.selectionText.c_str()));
            rightWidth = std::max(rightWidth, width(row.totalText.c_str()));
        }
        // Leave room for the tool strip on the left and the orientation widget on the right.
        const float left = x + labels + gap + leftWidth;
        const float slash = left + gap;
        const float end = slash + width("/") + gap + rightWidth;
        bool const both = end <= right;
        auto rowWidth = [&](const HardwareStats::Row& item)
        {
            return width(item.label) + gap + width(item.value.c_str());
        };
        float preferred = UI::Pixels(180);
        for (const auto& item : hardware.rows)
            preferred = std::max(preferred, rowWidth(item));
        const float last = both ? std::max(end, std::min(right, x + preferred)) : x + labels + gap + rightWidth;
        if (last > right || y + line * 2 > bottom)
            return;
        const float top = y;
        auto text = [&](float at, const char* value, ImU32 ink = IM_COL32_WHITE)
        {
            const float shadow = UI::Pixels(1);
            dl->AddText({at + shadow, y + shadow}, IM_COL32(0, 0, 0, 240), value);
            dl->AddText({at, y}, ink, value);
        };
        auto values = [&](const char* a, const char* b)
        {
            if (both)
            {
                text(left - width(a), a);
                text(slash, "/");
            }
            text(last - width(b), b);
            y += line;
        };
        values("Selected", "Total");
        for (auto const& row : rows)
        {
            if (row.totalText.empty())
                continue;
            if (y + line > bottom)
                break;
            text(x, row.label);
            values(row.selectionText.c_str(), row.totalText.c_str());
        }

        // Each queue gets its own share of the camera GPU span. Their command intervals can overlap.
        auto commands = [&](RHIDeviceQueueType queue) -> String
        {
            float duration = 0, tail = 0;
            if (view.frameGPU <= 0 || view.profilePaused)
                return "--";
            for (auto h : view.profileLayout.order)
            {
                if (view.passes[h].queue != queue)
                    continue;
                const auto& pass = view.profile[h];
                if (!pass.Split())
                    return "--";
                duration += std::max(0.f, pass.end - std::max(tail, pass.commandStart));
                tail = std::max(tail, pass.end);
            }
            return Format("{:.1f} ms  {:.0f}%", duration, duration * 100 / view.frameGPU);
        };
        auto resolution = [](RHIExtent2D extent) { return Format("{} x {}", extent.x, extent.y); };
        const auto& memory = view.graph->GetTransientMemoryStats();
        const bool upscale = view.extent != view.displayExtent;
        const bool compute = view.profileLayout.hasCompute;
        const bool asyncCompute = view.graph->IsAsyncComputeEnabled();
        using Highlight = HardwareStats::Highlight;
        const HardwareStats::Row info[] = {
            {"Renderer", pipelineNames[int(view.pipeline)]},
            {"Preset", RenderPresetName(view)},
            {"Resolution", resolution(view.extent)},
            {"FSR output", upscale ? resolution(view.displayExtent) : String{}},
            {"Frame", Format("{:.0f} FPS  {:.1f} ms", ImGui::GetIO().Framerate, FrameTimeMS())},
            {"Graph GPU", view.profilePaused ? String("Paused") :
                          view.frameGPU > 0 ? Format("{:.2f} ms", view.frameGPU) : String("--")},
            {"Graph memory", Format("{:.1f} MiB", memory.allocatedBytes / (1024. * 1024.))},
            {"Async Compute", asyncCompute ? "On" : "Off", asyncCompute ? Highlight::Enabled : Highlight::Normal},
            {"Graphics cmds", commands(RHIDeviceQueueType::Graphics)},
            {"Compute cmds", compute ? commands(RHIDeviceQueueType::Compute) : String{}},
        };
        float start = x, finish = last;
        auto block = [&](Span<const HardwareStats::Row> items)
        {
            float blockWidth = UI::Pixels(180);
            int count = 0;
            for (const auto& item : items)
                if (!item.value.empty())
                {
                    ++count;
                    blockWidth = std::max(blockWidth, rowWidth(item));
                }
            y += gap;
            if (y + count * line > bottom && finish + 3 * gap + blockWidth <= right)
            {
                start = finish + 3 * gap;
                y = top;
            }
            finish = std::min(right, std::max(finish, start + blockWidth));
            for (const auto& item : items)
            {
                if (y + line > bottom)
                    break;
                if (item.value.empty())
                    continue;
                const float at = finish - width(item.value.c_str());
                if (at < start + width(item.label) + gap)
                    continue;
                const auto ink = item.highlight == Highlight::OverBudget ? UI::OverBudgetColor : IM_COL32_WHITE;
                text(start, item.label, ink);
                text(at, item.value.c_str(), item.highlight == Highlight::Enabled ? UI::EnabledColor : ink);
                y += line;
            }
        };
        block(info);
        block(hardware.rows);
    }

    static void DrawLuminanceHistogram(ImDrawList* dl, ImVec2 origin, ImVec2 size,
                                       Postprocess::CameraMeterReading const& reading)
    {
        const float pad = UI::Pixels(5);
        const float width = std::min(UI::Pixels(168), size.x - 4 * pad);
        const float height = UI::Pixels(40);
        const float line = ImGui::GetTextLineHeight();
        if (width < UI::Pixels(90) || size.y < height + 3 * line + 6 * pad)
            return;
        ImVec2 end{origin.x + size.x - 2 * pad, origin.y + size.y - line - 5 * pad};
        ImVec2 start{end.x - width, end.y - height - 2 * line - pad};
        dl->AddRectFilled({start.x - pad, start.y - pad}, {end.x + pad, end.y + pad},
                          IM_COL32(18, 18, 20, 210), UI::Pixels(3));
        const auto ink = IM_COL32(235, 235, 235, 255);
        dl->AddText(start, ink, "Scene luminance (EV)");
        const auto peak = *std::max_element(std::begin(reading.bins), std::end(reading.bins));
        const float baseline = end.y - line;
        const float step = width / std::size(reading.bins);
        for (size_t bin = 0; peak && bin < std::size(reading.bins); ++bin)
        {
            float h = height * float(reading.bins[bin]) / float(peak);
            if (h > 0)
                dl->AddRectFilled({start.x + bin * step, baseline - std::max(1.f, h)},
                                  {start.x + (bin + 1) * step, baseline}, ImGui::GetColorU32(ImGuiCol_PlotHistogram));
        }
        dl->AddLine({start.x, baseline}, {end.x, baseline}, ink);
        dl->AddText({start.x, baseline}, ink, "-12");
        dl->AddText({start.x + width * .5f - ImGui::CalcTextSize("0").x * .5f, baseline}, ink, "0");
        dl->AddText({end.x - ImGui::CalcTextSize("+12").x, baseline}, ink, "+12");
    }

    static bool DragFocusPoint(ImRect const& viewport, ImVec2& point, float2& target)
    {
        const ImVec2 halfSize{UI::Pixels(10), UI::Pixels(10)};
        const ImRect hitBox{point - halfSize, point + halfSize};
        const ImGuiID id = ImGui::GetID("##focusPoint");
        if (!ImGui::ItemAdd(hitBox, id, nullptr, ImGuiItemFlags_NoNav))
            return false;

        bool hovered, held;
        ImGui::ButtonBehavior(hitBox, id, &hovered, &held, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_NoNavFocus);
        if (hovered || held)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        const bool released = ImGui::IsItemDeactivated() && ImGui::IsMouseReleased(ImGuiMouseButton_Left);
        if ((held || released) && ImGui::IsMousePosValid())
        {
            // Preserve where the ring was grabbed, even when the drag leaves the viewport.
            point = ImClamp(ImGui::GetMousePos() - ImGui::GetCurrentContext()->ActiveIdClickOffset + halfSize,
                            viewport.Min, viewport.Max);
            target = {(point.x - viewport.Min.x) / viewport.GetWidth(), (point.y - viewport.Min.y) / viewport.GetHeight()};
        }
        return held || released;
    }

    static void DrawFocusGuides(ImDrawList* dl, ImRect const& viewport, ImVec2 point)
    {
        const float gap = UI::Pixels(10);
        auto guide = [&](ImVec2 from, ImVec2 to)
        {
            if (to.x < from.x || to.y < from.y)
                return;
            dl->AddLine(from, to, IM_COL32(0, 0, 0, 85), UI::Pixels(1.5f));
            dl->AddLine(from, to, IM_COL32(255, 255, 255, 150), UI::Pixels(.65f));
        };
        guide({viewport.Min.x, point.y}, {point.x - gap, point.y});
        guide({point.x + gap, point.y}, {viewport.Max.x, point.y});
        guide({point.x, viewport.Min.y}, {point.x, point.y - gap});
        guide({point.x, point.y + gap}, {point.x, viewport.Max.y});
    }

    void Workspace::DrawViewport(int i)
    {
        auto& v = View(i);
        const bool gameViewport = i == gameView;
        float width = ImGui::GetContentRegionAvail().x, side = ImGui::GetFrameHeight();
        float gap = ImGui::GetStyle().ItemSpacing.x;
        auto title = Format(PSI_CAMERA "  {}", v.name);
        const float pickerWidth = UI::Pixels(152);
        const float renderWidth = side;
        const float minWidth = ImGui::CalcTextSize(title.c_str()).x + 3 * (side + gap) +
                               2 * ImGui::GetStyle().FramePadding.x;
        const float probeWidth = 3 * side + 2 * UI::Pixels(1);
        const float queueWidth = v.pipeline == Pipeline::Raster ? side + gap : 0.f;
        const bool compactProbes = width < minWidth + probeWidth + gap + queueWidth;
        const float renderTools = gameViewport ? pickerWidth + renderWidth + 2 * gap
                                               : (compactProbes ? side : probeWidth) + gap;
        const float toolbarTail = renderTools + queueWidth;
        const float compactWidth = minWidth + toolbarTail;
        const auto caps = device->GetCapabilities();
        const bool renderPreview = still && renderCamera == i;
        if (renderPreview)
        {
            if (!DrawRenderProgress(i))
                return;
        }
        else if (width < compactWidth)
        {
            ImGui::SetNextItemWidth(width);
            ImGui::SetNextWindowSizeConstraints({UI::Pixels(210), 0}, {FLT_MAX, FLT_MAX});
            if (ImGui::BeginCombo("##viewSettings", title.c_str()))
            {
                Focus(i);
                UI::Property("Camera");
                SceneCameraCombo(v, *scene);
                UI::Property("Renderer");
                if (PipelineCombo(v, caps))
                    selectedPass = -1;
                UI::Property("Debug view");
                if (DisplayCombo(v))
                    selectedPass = -1;
                if (!gameViewport)
                    OverlayMenu(*this);
                if (gameViewport)
                {
                    UI::Property("Base resolution");
                    ResolutionCombo(v);
                    RenderButton(*this, i);
                    if (still)
                        ImGui::CloseCurrentPopup();
                }
                ImGui::EndCombo();
            }
        }
        else
        {
            if (UI::ToolbarTab(title.c_str(), ActiveView() == i))
                Focus(i);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(
                std::clamp(ImGui::GetContentRegionAvail().x - 4 * (side + gap) - toolbarTail, side, UI::Pixels(140)));
            if (SceneCameraCombo(v, *scene))
                Focus(i);
            ImGui::SameLine();
            const bool changedEngine = ShadingRow(v, true, caps, side + gap + toolbarTail);
            bool changed = changedEngine;
            ImGui::SameLine();
            auto divider = ImGui::GetCursorScreenPos();
            divider.x -= gap * .5f;
            ImGui::GetWindowDrawList()->AddLine({divider.x, divider.y + UI::Pixels(2)},
                                                {divider.x, divider.y + side - UI::Pixels(2)},
                                                ImGui::GetColorU32(ImGuiCol_Separator));
            changed |= ShadingRow(v, false, caps, toolbarTail);
            if (v.pipeline == Pipeline::Raster)
            {
                ImGui::SameLine();
                changed |= DebugQueueFilter(v, true);
            }
            if (changed)
            {
                // The engine buttons also work on an unfocused split.
                const bool switched = focused != i;
                Focus(i);
                if (switched && changedEngine && !game)
                    SyncRenderSettings(true);
                selectedPass = -1;
            }
            ImGui::SameLine();
            if (!gameViewport)
            {
                if (bakeMode == BakeMode::APV)
                    DrawProbeToolbar(i, compactProbes);
                else
                    ImGui::TextDisabled("%s", bakeModeNames[int(bakeMode)]);
            }
            else
            {
                float spare = ImGui::GetContentRegionAvail().x - renderWidth - gap - pickerWidth;
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, spare));
                RenderButton(*this, i);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(pickerWidth);
                ResolutionCombo(v);
            }
        }
        auto p = ImGui::GetCursorScreenPos();
        auto avail = ImGui::GetContentRegionAvail();
        if (!gameViewport || renderPreview)
            avail.y -= ImGui::GetTextLineHeightWithSpacing() + 3;
        if (avail.x < 2 || avail.y < 2)
            return;
        const ImVec2 footer{p.x, p.y + avail.y + ImGui::GetStyle().ItemSpacing.y};
        const auto scale = ImGui::GetIO().DisplayFramebufferScale;
        v.viewportExtent = {uint32_t(std::max(1.f, avail.x * scale.x)), uint32_t(std::max(1.f, avail.y * scale.y))};
        const auto base = renderPreview ? still->extent : v.BaseExtent();
        if (renderPreview || v.resolutionPreset != 0)
        {
            const float fit = std::min(avail.x * scale.x / base.x, avail.y * scale.y / base.y);
            const ImVec2 fitted{base.x * fit / scale.x, base.y * fit / scale.y};
            p += (avail - fitted) * .5f;
            avail = fitted;
            ImGui::SetCursorScreenPos(p);
        }
        if (renderPreview)
        {
            if (still->ubo.accumulatedFrames)
                ImGui::Image(still->image, avail);
            else
                ImGui::Dummy(avail);
            if (ImGui::IsItemClicked())
                Focus(i);
            ImGui::SetCursorScreenPos(footer);
            ImGui::TextDisabled("  %s    %u x %u    Rendering", pipelineNames[int(still->pipeline)], base.x, base.y);
            return;
        }
        if (v.TracesPaths())
        {
            tracePreviewRequested = true;
            if (scene->gpu->textureStreaming.PathTracingMip() >= 0 && !scene->gpu->FixedTextureMipReady())
            {
                auto message = scene->gpu->FixedTextureBudgetError();
                if (message.empty())
                    message = Format("Loading textures for Bake Mip Level {}…", scene->gpu->textureStreaming.fixedMip);
                ImGui::Dummy(avail);
                if (!gameViewport && ImGui::IsItemClicked()) Focus(i);
                const float wrap = std::max(1.f, avail.x - 2 * ImGui::GetStyle().ItemSpacing.x);
                const auto size = ImGui::CalcTextSize(message.c_str(), nullptr, false, wrap);
                const auto pos = p + ImMax(ImVec2(0, 0), (avail - size) * .5f);
                ImGui::PushClipRect(p, p + avail, true);
                ImGui::RenderTextWrapped(pos, message.c_str(), nullptr, wrap);
                ImGui::PopClipRect();
                return;
            }
        }
        RHIExtent2D size = glm::max(base * uint32_t(v.resolutionPercent) / 100u, RHIExtent2D(1));
        const auto mode = gameViewport || game
            ? (scene->lightmap.enabled && lightmap ? BakeMode::Lightmap : BakeMode::APV)
            : bakeMode;
        auto field = mode == BakeMode::APV ? nullptr : lightmap;
        const bool only = !(gameViewport || game) && lightmapOnly;
        if (v.bakeMode != mode || v.lightmap != field ||
            (field && mode == BakeMode::Lightmap && v.lightingOnly != only))
        {
            v.bakeMode = mode;
            v.lightmap = field;
            v.lightingOnly = only;
            v.rebuild = true;
        }
        v.lightmapEV = lightmapEV;
        v.lightingOnly = only;
        // Resolve the scene bake before constructing any heatmap bindings.
        if (!gameViewport && mode == BakeMode::APV && (v.config.probeDebug >= 7 || v.probeMetrics))
        {
            auto& activeProbes = publishedProbes;
            auto debug = FindProbeDebug(activeProbes);
            uint32_t mode = v.config.probeDebug;
            if (mode >= ProbeSamples && ProbeMetricUnavailable(mode, debug.get()))
            {
                v.config.probeDebug = mode = 0;
                v.rebuild = true;
            }
            auto metrics = mode >= 7 ? debug : nullptr;
            if (metrics != v.probeMetrics)
            {
                v.probeMetrics = metrics;
                v.metricBudget = metrics ? activeProbes->paths : 0;
                v.rebuild = true;
            }
        }
        bool const useFSR = v.UsesFSR(*scene);
        RHIExtent2D presentation = size;
        if (useFSR)
        {
            // Raster allocates at least 16x16. Use its true input extent even for a narrow dock.
            size = {std::max(size.x, 16u), std::max(size.y, 16u)};
            presentation = glm::max(size, base);
        }
        v.rebuild |= presentation.x != v.displayExtent.x || presentation.y != v.displayExtent.y ||
                     v.builtPTScene.RequiresRebuild(*scene->gpu, v.pipeline) ||
                     (v.pipeline == Pipeline::Raster && (v.builtRasterQueues != scene->gpu->GetRasterQueueMask() ||
                         v.builtRasterAdditive != scene->gpu->HasRasterAdditive() ||
                         ((v.config.UsesFrontLayer() || v.frontDiagnostic != RasterFrontLayer::Off) &&
                          v.builtRasterFrontQueues != scene->gpu->GetRasterFrontQueues()))) ||
                     v.builtFSR != useFSR || v.hdrOutput != HDROutput();
        v.hdrOutput = HDROutput();
        const bool lightBVH = !gameViewport && showLightBVH;
        v.rebuild |= v.drawLightBVH != lightBVH;
        v.drawLightBVH = lightBVH;
        if (v.rebuild || !v.graph || size.x != v.extent.x || size.y != v.extent.y ||
            v.UsesPostDepthOfField(*scene) != v.builtPostDepthOfField)
        {
            if (v.graph)
                device->WaitIdle();
            v.Build(device, *pipelineCache, jobs.get(), *scene, size, asyncCompute, presentation);
            if (ActiveView() == i)
                selectedPass = -1;
        }
        v.visible = true;
        if (gameViewport || (v.TracesPaths() && !v.graph->GetFrame()))
        {
            // DrawGame samples this rectangle before Play and submits its image only if Play succeeds.
            ImGui::Dummy(avail);
            return;
        }
        ImGui::Image(v.image, avail);
        ViewportDropTarget(i, p, avail);

        auto col = ImGui::GetStyleColorVec4(ImGuiCol_CheckMark);
        v.outlineColor = {col.x, col.y, col.z, col.w};
        auto grid = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
        bool matrixProjection = IsMatrixProjection(v.ubo.displayProjection);
        v.gridColor = {grid.x, grid.y, grid.z, showGrid ? grid.w * .4f : 0.f};
        bool hovered = ImGui::IsItemHovered();
        bool hoverForGuides = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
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
        const ImRect viewport{p, p + avail};
        ImGui::PushClipRect(viewport.Min, viewport.Max, true);
        const bool picking = objectPicker.Active();
        const bool autoFocus = !picking && v.AutoFocusActive(*scene);
        ImVec2 focusPoint{p.x + v.meter.focusPoint.x * avail.x, p.y + v.meter.focusPoint.y * avail.y};
        bool draggingFocus = autoFocus && v.drag == ViewportDrag::None && !io.WantTextInput &&
            DragFocusPoint(viewport, focusPoint, v.meter.focusPoint);
        if (draggingFocus && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            CancelPicks();
        if (autoFocus && hoverForGuides)
        {
            const double now = ImGui::GetTime();
            if (v.focusHoverStart < 0)
                v.focusHoverStart = now;
            if (std::fmod(now - v.focusHoverStart, 1.0) < .5)
                DrawFocusGuides(dl, viewport, focusPoint);
        }
        else
            v.focusHoverStart = -1;
        if (v.meter.histogram && v.display == Display::Rendered)
            DrawLuminanceHistogram(dl, p, avail, v.meterReading);
        if (bones && matrixProjection)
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
        SunArc sun;
        int hoveredGizmoNode = DrawSceneGizmos(v, p, avail, hovered, sun);
        ImDrawListSplitter layers;
        layers.Split(dl, 2);
        // Submit overlay widgets first for hit testing and draw them above the object handles.
        layers.SetCurrentChannel(dl, 1);
        bool overGizmo = DrawNavigation(i, p, avail) || draggingFocus;
        bool overFocusControl = false;
        const int selected = selection.PrimaryNode();
        auto camera = v.FocusGuideCamera(*scene, selected, editingLens);
        if (!camera && editingLens)
            camera = v.FocusGuideCamera(*scene, selected);
        if (!(game && still) && camera && avail.x >= UI::Pixels(130) && avail.y >= UI::Pixels(80))
        {
            auto resume = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos({p.x + (avail.x - UI::Pixels(124)) * .5f,
                                       p.y + avail.y - ImGui::GetFrameHeight() - UI::Pixels(6)});
            auto& optics = *camera >= 0 ? scene->cameras[*camera].lens : v.lens;
            ImGui::PushID(*camera);
            ImGui::SetNextItemWidth(UI::Pixels(124));
            const bool locked = *camera == v.sceneCamera && autoFocus;
            float distance = locked ? v.AutofocusDistance().value_or(optics.focus) : optics.focus;
            ImGui::BeginDisabled(locked);
            if (ImGui::DragFloat("##guideFocus", &distance, std::max(.001f, distance * .005f),
                                 .1f, 1000.f, "Focus %.3f m", ImGuiSliderFlags_AlwaysClamp))
            {
                optics.focus = distance;
                CameraEdited(*camera, &v, true);
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemActivated())
                Focus(i);
            if (ImGui::IsItemActive())
                editingLens = &optics;
            if (!locked)
                ImGui::SetItemTooltip("Drag to focus %s. Ctrl-click to enter a distance.",
                    *camera >= 0 ? scene->nodes[scene->cameras[*camera].node].name.c_str() : "the editor camera");
            overFocusControl = ImGui::IsItemHovered() || ImGui::IsItemActive() || ImGui::IsItemDeactivated();
            ImGui::PopID();
            ImGui::SetCursorScreenPos(resume);
            overGizmo |= overFocusControl;
        }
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
        bool overSun = (sun.hdri || sun.node >= 0) && DrawSunArc(v, sun, hovered && !overGizmo);
        bool overProbe = DrawProbeGizmos(i, p, avail, hovered && !overGizmo && !overSun) || overSun;
        overGizmo |= overProbe;
        if (ImGui::IsMouseClicked(0))
        {
            v.pressedPickerTicket = picking ? objectPicker.ticket : 0;
            v.pressedGizmoNode = overGizmo ? -1 : hoveredGizmoNode;
        }
        bool overControls = overGizmo;
        ImVec2 gizmoCenter;
        layers.SetCurrentChannel(dl, 0);
        bool playBody = game && selected >= 0 && game->session.HasBody(selected);
        int parent = selected < 0 ? -1 : scene->nodes[selected].parent;
        bool localFrame = playBody || parent < 0 || determinant(mat3(scene->nodes[parent].world)) != 0.f;
        if (!picking && !(game && still) && gizmos && focused == i && selected >= 0 && matrixProjection && localFrame &&
            !(playBody && operation == 2) && (!selection.MultipleNodes() || CanTransformGroup(operation == 2)) &&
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
            bool navigating = suppressDrag || overProbe || draggingFocus || overFocusControl ||
                (v.drag != ViewportDrag::None && ImGui::IsAnyMouseDown()) || (io.KeyAlt && !ImGuizmo::IsUsing());
            if (navigating)
                ImGuizmo::Enable(false);
            if (ImGuizmo::Manipulate(&v.ubo.view[0][0], &v.ubo.proj[0][0], ops[operation], ImGuizmo::LOCAL,
                                     &world[0][0], nullptr, io.KeyCtrl ? snap[operation] : nullptr))
            {
                if (selection.MultipleNodes())
                {
                    static constexpr const char* labels[] = {"Move Selection", "Rotate Selection", "Scale Selection"};
                    TransformGroup(world * inverse(node.OriginWorld()), labels[operation], true);
                }
                else if (game)
                {
                    auto local = playBody || node.parent < 0 ? world : inverse(scene->nodes[node.parent].world) * world;
                    SetPlayTransform(selected, Transform::FromMatrix(local), float3(0));
                }
                else
                {
                    auto local = node.parent < 0 ? world : inverse(scene->nodes[node.parent].world) * world;
                    bool light = std::any_of(scene->lights.begin(), scene->lights.end(),
                                             [&](auto const& l) { return l.node == selected; });
                    static constexpr const char* labels[][2] = {
                        {"Move Object", "Move Light"}, {"Rotate Object", "Rotate Light"}, {"Scale Object", "Scale Light"}};
                    BeginTransform(selected, labels[operation][light], true);
                    node.SetRestAtOrigin(Transform::FromMatrix(local), float3(0));
                }
            }
            if (navigating)
                ImGuizmo::Enable(true);
            else
                overGizmo |= ImGuizmo::IsOver() || ImGuizmo::IsUsing();
        }
        layers.Merge(dl);
        if (showSceneStatistics)
        {
            statistics.hardware.Update(*device.Get<VulkanDevice>(), ImGui::GetTime());
            statistics.Draw(dl, p, avail, v);
        }
        if (autoFocus)
        {
            dl->AddCircle(focusPoint, UI::Pixels(5), IM_COL32(0, 0, 0, 200), 16, UI::Pixels(3));
            dl->AddCircle(focusPoint, UI::Pixels(5), IM_COL32(255, 255, 255, 220), 16, UI::Pixels(1));
        }
        ImGui::PopClipRect();
        bool freeInput = !io.WantTextInput && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
        bool leftDown = ImGui::IsMouseDown(ImGuiMouseButton_Left);
        bool rightDown = ImGui::IsMouseDown(ImGuiMouseButton_Right);
        bool middleDown = ImGui::IsMouseDown(ImGuiMouseButton_Middle);
        if (hovered && freeInput && v.drag == ViewportDrag::None)
        {
            if (!overGizmo && !rightDown && !middleDown && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                v.drag = io.KeyCtrl ? ViewportDrag::PendingTogglePick : ViewportDrag::PendingPick;
            else if (objectPicker.cancelFrame != ImGui::GetFrameCount() && !overControls && !leftDown && !middleDown &&
                     ImGui::IsMouseClicked(ImGuiMouseButton_Right))
                v.drag = ViewportDrag::PendingMenu;
            else if (!overControls && !leftDown && !rightDown && ImGui::IsMouseClicked(ImGuiMouseButton_Middle))
                v.drag = ViewportDrag::Pan;
        }
        bool pendingPick = v.drag == ViewportDrag::PendingPick || v.drag == ViewportDrag::PendingTogglePick;
        bool leftGesture = pendingPick || v.drag == ViewportDrag::Orbit;
        bool rightGesture = v.drag == ViewportDrag::PendingMenu || v.drag == ViewportDrag::Fly;
        bool canNavigate = focused == i && freeInput;
        bool canFly = canNavigate && rightGesture && rightDown;
        bool leftDragging = ImGui::IsMouseDragging(ImGuiMouseButton_Left);
        bool rightDragging = ImGui::IsMouseDragging(ImGuiMouseButton_Right);
        bool pan = canNavigate && v.drag == ViewportDrag::Pan && ImGui::IsMouseDragging(ImGuiMouseButton_Middle);
        bool wheel = hovered && !overGizmo && io.MouseWheel != 0;
        float walk = canFly ? float(ImGui::IsKeyDown(ImGuiKey_W)) - float(ImGui::IsKeyDown(ImGuiKey_S)) : 0;
        float strafe = canFly ? float(ImGui::IsKeyDown(ImGuiKey_D)) - float(ImGui::IsKeyDown(ImGuiKey_A)) : 0;
        if (canNavigate && pendingPick &&
            (leftDragging || (io.KeyAlt && ImGui::IsMouseClicked(ImGuiMouseButton_Left))))
        {
            v.drag = ViewportDrag::Orbit;
            v.SetOrbitSelection(*scene, selected);
        }
        if (!canFly || v.drag != ViewportDrag::Fly)
            v.flight = {};
        if (canFly && (rightDragging || walk || strafe))
            v.drag = ViewportDrag::Fly;
        ImVec2 look{};
        if (canNavigate && v.drag == ViewportDrag::Orbit && leftDragging)
            look = io.MouseDelta;
        else if (canFly && v.drag == ViewportDrag::Fly)
        {
            if (SDL_GetWindowRelativeMouseMode(window))
                look = relativeMotion;
            else
            {
                if (rightDragging)
                    look = io.MouseDelta;
                SDL_SetWindowRelativeMouseMode(window, true);
            }
        }
        const bool flying = walk || strafe || v.flight.boostSeconds > 0;
        if (look.x || look.y || pan || wheel || flying)
        {
            v.BeginNavigation(*scene);
            if (look.x || look.y)
                v.Orbit(look, v.drag == ViewportDrag::Fly);
            if (pan)
                v.Pan(io.MouseDelta, avail.y);
            if (wheel)
                v.Zoom(io.MouseWheel);
            if (flying)
                v.target += v.flight.Displacement(v.rotation * float3(strafe, 0, -walk), v.moveSpeed, io.KeyShift,
                                                  io.DeltaTime);
            // Progressive samples belong to one camera pose. RELAX reprojects moving views.
            v.ubo.accumulatedFrames = 0;
        }
        auto pickAtMouse = [&](PickMode mode)
        {
            CancelPicks();
            v.pickerTicket = picking ? objectPicker.ticket : 0;
            v.pickMode = mode;
            v.pickVolumeBounds = showVolumes;
            v.pickX = std::clamp(int((io.MousePos.x - p.x) * size.x / avail.x), 0, int(size.x) - 1);
            v.pickY = std::clamp(int((io.MousePos.y - p.y) * size.y / avail.y), 0, int(size.y) - 1);
        };
        if (pendingPick && v.pressedPickerTicket == (picking ? objectPicker.ticket : 0) && ImGui::IsMouseReleased(0) &&
            hovered && !overGizmo && !ImGui::IsMouseDragPastThreshold(0))
        {
            auto mode = v.drag == ViewportDrag::PendingTogglePick ? PickMode::Toggle : PickMode::Single;
            if (hoveredGizmoNode >= 0 && hoveredGizmoNode == v.pressedGizmoNode)
            {
                if (picking)
                    objectPicker.Submit(objectPicker.ticket, documentGeneration,
                                        scene->nodes[hoveredGizmoNode].documentID);
                else
                    ApplyViewportPick(hoveredGizmoNode, mode);
            }
            else
                pickAtMouse(mode);
        }
        if (v.drag == ViewportDrag::PendingMenu && hovered && !overControls &&
            ImGui::IsMouseReleased(ImGuiMouseButton_Right) && !ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Right))
        {
            if (overGizmo || hoveredGizmoNode >= 0)
                ApplyViewportPick(overGizmo ? selected : hoveredGizmoNode, PickMode::ContextMenu);
            else if (scene->instances.empty() && (!showVolumes || scene->volumes.empty()))
                SelectNode(-1);
            else
                pickAtMouse(PickMode::ContextMenu);
            ImGui::OpenPopup("Object actions");
        }
        if (ImGui::BeginPopup("Object actions"))
        {
            DrawSceneContextMenu(v.pickMode == PickMode::ContextMenu);
            ImGui::EndPopup();
        }
        else if (v.pickMode == PickMode::ContextMenu)
            CancelPicks();
        if ((leftGesture && !leftDown) || (rightGesture && !rightDown) || (v.drag == ViewportDrag::Pan && !middleDown))
            v.drag = ViewportDrag::None;
        if (!leftDown)
            v.pressedGizmoNode = -1;
        ImGui::SetCursorScreenPos(footer);
        const auto samples = v.ubo.accumulatedFrames;
        const bool tracing = v.pipeline == Pipeline::Progressive;
        const bool compact = tracing && samples && width < UI::Pixels(265);
        if (!compact && v.display == Display::TextureLOD && v.ubo.textureMipDebug < std::size(mipViews))
            ImGui::TextDisabled("  Texture LOD / %s     %u x %u", mipViews[v.ubo.textureMipDebug], size.x, size.y);
        else if (v.display == Display::DirectDenoiser)
            ImGui::TextDisabled("  DIRECT denoiser / %s     %u x %u", directViews[v.directChannel].name, size.x, size.y);
        else if (v.display == Display::VisibilityBuffer)
            ImGui::TextDisabled("  VBuffer / %s     %u x %u", visibilityViews[v.ubo.visibilityDebug].name, size.x, size.y);
        else if (!compact)
            ImGui::TextDisabled("  %s     %u x %u",
                                v.pipeline == Pipeline::Raster && v.display == Display::Normals
                                    ? "GBuffer 1"
                                    : outputs[int(v.display)].name,
                                size.x, size.y);
        if (tracing)
        {
            auto count = Format("{} spp", samples);
            if (!compact)
            {
                ImGui::SameLine();
                ImGui::TextUnformatted(count.c_str());
            }
            if (samples)
            {
                if (!compact)
                    ImGui::SameLine();
                const float barWidth = std::min(UI::Pixels(v.sampleLimit ? 310 : 158), ImGui::GetContentRegionAvail().x);
                auto progress = UI::Progress::Measure(v.traceTimer.Elapsed(), samples, v.sampleLimit);
                progress.finished = progress.fraction >= 1;
                progress.paused = v.tracePaused;
                UI::TimedProgressBar(progress, std::max(1.f, barWidth), ImGui::GetTextLineHeight(),
                                     compact ? count.c_str() : nullptr);
            }
        }
        if (v.LightmapView())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", lightmapJob ? LightmapProgress().stage :
                                v.lightmap ? bakeModeNames[int(v.bakeMode)] : "No lightmap  /  Bake to preview");
        }
        else if (publishedProbes && v.pipeline == Pipeline::Raster && v.bakeMode == BakeMode::APV)
            DrawProbeStatus(i);
    }
    void Workspace::Focus(int i)
    {
        if (i != gameView && focused != i)
        {
            auto& previous = views.at(focused);
            if (previous.drag == ViewportDrag::Fly)
                SDL_SetWindowRelativeMouseMode(window, false);
            previous.drag = ViewportDrag::None;
            focused = i;
            if (!game)
                observedRenderSettings.Capture(views.at(focused), scene->gpu->textureStreaming);
            selectedPass = -1;
        }
    }

    static void FrameTimeGraph(float width)
    {
        // Reuse the FPS counter's rolling window. Keep individual frames visible even when the average is stable.
        const auto& ctx = *ImGui::GetCurrentContext();
        const auto& samples = ctx.FramerateSecPerFrame;
        constexpr int capacity = IM_ARRAYSIZE(samples);
        const int count = ctx.FramerateSecPerFrameCount;
        ImGui::Dummy({width, ImGui::GetFrameHeight()});
        if (!count)
            return;
        const auto pad = ImVec2(UI::Pixels(2), UI::Pixels(3));
        const auto a = ImGui::GetItemRectMin() + pad;
        const auto b = ImGui::GetItemRectMax() - pad;
        const float step = (b.x - a.x) / (capacity - 1);
        const float limit = std::max(1.f, 2 * FrameTimeMS());
        auto* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(a, b, ImGui::GetColorU32(ImGuiCol_FrameBg), UI::Pixels(2));
        ImVec2 points[capacity];
        float peak = 0;
        for (int i = 0; i < count; ++i)
        {
            const int index = (ctx.FramerateSecPerFrameIdx + capacity - count + i) % capacity;
            const float ms = 1000.f * samples[index];
            peak = std::max(peak, ms);
            points[i] = {b.x - step * (count - 1 - i), b.y - (b.y - a.y) * std::min(ms / limit, 1.f)};
            if (ms > limit)
                dl->AddCircleFilled(points[i], UI::Pixels(1.6f), ImGui::GetColorU32(ImGuiCol_PlotHistogram));
        }
        dl->AddPolyline(points, count, ImGui::GetColorU32(ImGuiCol_PlotLines), 0, UI::Pixels(1.25f));
        ImGui::SetItemTooltip("Last %d frames   /   %.1f ms average   /   %.1f ms peak\nScale 0 - %.1f ms",
                              count, FrameTimeMS(), peak, limit);
    }

    void Workspace::DrawStatus()
    {
        const int selected = selection.PrimaryNode();
        auto* vp = ImGui::GetMainViewport();
        if (ImGui::BeginViewportSideBar("##Editor status", vp, ImGuiDir_Down, UI::Pixels(25),
                                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings |
                                            ImGuiWindowFlags_MenuBar))
        {
            if (ImGui::BeginMenuBar())
            {
                ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_PlotLines), PSI_BULLET);
                ImGui::TextUnformatted(cookJob.IsValid() ? "Cooking desktop scene"
                                           : game        ? (game->session.paused ? "Play paused" : "Playing")
                                                         : (loads.empty() ? "Scene ready" : "Loading asset"));
                ImGui::Separator();
                const bool baking = !still && (lightmapJob || requestProbeBake || probeBake.Active());
                const float gap = ImGui::GetStyle().ItemSpacing.x;
                const float graphWidth = UI::Pixels(vp->Size.x > UI::Pixels(650) ? 120 : 72);
                const auto counter = Format("{:.0f} FPS   {:.1f} ms", ImGui::GetIO().Framerate, FrameTimeMS());
                const float counterX = vp->Size.x - graphWidth - ImGui::CalcTextSize(counter.c_str()).x - 3 * gap;
                const bool showCounter = counterX >= ImGui::GetCursorPosX() + gap;
                const auto position = game ? Format("Tick {}", game->session.ticks) :
                    Format("Frame {}", std::lround((solo ? clipTime : playhead) * 24));
                const float frameX = counterX - ImGui::CalcTextSize(position.c_str()).x -
                                     ImGui::CalcTextSize("Vulkan").x - 5 * gap;
                const bool showFrame = frameX > ImGui::GetCursorPosX() + 2 * gap;
                const float right = (showFrame ? frameX : showCounter ? counterX : vp->Size.x) - 2 * gap;
                if (baking || completedTask)
                {
                    ImGui::TextUnformatted(baking ? "Bake" : completedTask);
                    const float width = std::min(right - ImGui::GetCursorPosX(), UI::Pixels(baking ? 460 : completedPaths ? 235 : 120));
                    if (width > UI::Pixels(42))
                    {
                        auto p = lightmapJob ? LightmapProgress() : baking ? ProbeProgress() :
                            UI::Progress{.elapsed = jobTimer.Elapsed(), .fraction = 1., .finished = true, .paths = completedPaths};
                        auto debug = !baking && completedPaths ? completedProbeDebug.lock() : nullptr;
                        if (debug)
                            p.SetProbeStats(*debug);
                        UI::TimedProgressBar(p, width, ImGui::GetFrameHeight());
                    }
                    ImGui::Separator();
                }
                auto& view = View(ActiveView());
                auto context = selected >= 0 ? Format("{}  /  {}", scene->name, scene->nodes[selected].name)
                                             : Format("{}  /  {}", view.name, pipelineNames[int(view.pipeline)]);
                if (ImGui::GetCursorPosX() + ImGui::CalcTextSize(context.c_str()).x <= right)
                    ImGui::TextDisabled("%s", context.c_str());
                if (showFrame && ImGui::GetCursorPosX() <= frameX)
                {
                    ImGui::SetCursorPosX(frameX);
                    ImGui::TextDisabled("%s", position.c_str());
                    ImGui::Separator();
                    ImGui::TextDisabled("Vulkan");
                    ImGui::Separator();
                }
                if (showCounter && ImGui::GetCursorPosX() <= counterX)
                {
                    ImGui::SetCursorPosX(counterX);
                    ImGui::TextUnformatted(counter.c_str());
                    FrameTimeGraph(graphWidth);
                }
                ImGui::EndMenuBar();
            }
        }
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
        const bool canAlign = CanAlignSelectedToView();
        const Command workspaceCommands[] = {
            {PSI_SITEMAP, "Split camera view", "Viewport", true},
            {PSI_LINK, "Inspect NLA strips", "Animation", true},
            {PSI_LIST_ALT, "Preview source clips", "Animation", !scene->clips.empty()},
            {PSI_SCREENSHOT, "Frame selected", "Viewport", true},
            {PSI_LIST_ALT, "Close camera view", "Viewport", panes.children[0] != nullptr},
            {PSI_FOLDER_OPEN_ALT, "Open project document", "File", true},
            {PSI_PLUS_SIGN, "Append scene", "File", true},
            {PSI_PICTURE, "Render image", "Rendering", CanRenderImage(ActiveView())},
            {PSI_MOVE, "Align Selected to View", "Viewport", canAlign},
            {PSI_MOVE, "Move to View", "Viewport", canAlign},
            {PSI_TRASH, "Delete Selected", "Object", selection.PrimaryNode() >= 0}};
        Array<String, documentActions.size()> labels;
        Vector<Command> commands(std::begin(workspaceCommands), std::end(workspaceCommands), GLOBAL_ALLOC);
        for (size_t i = 0; i < documentActions.size(); ++i)
        {
            auto const& action = documentActions[i];
            labels[i] = CommandLabel(action.command);
            commands.push_back({PSI_FILE_ALT, labels[i].c_str(), action.menu, CanExecute(action.command)});
        }
        const int scriptStart = int(commands.size());
        Vector<Pair<ScriptPackage*, size_t>> scriptCommands(GLOBAL_ALLOC);
        for (auto& [id, package] : scripts.Packages())
            for (size_t i = 0; i < package->Commands().size(); ++i)
            {
                commands.push_back(
                    {PSI_FILE_ALT, package->Commands()[i].title.c_str(), package->ScopeName().c_str(), CanRunScript()});
                scriptCommands.emplace_back(package.get(), i);
            }
        Vector<int> matches(GLOBAL_ALLOC);
        for (int i = 0; i < int(commands.size()); i++)
            if (commands[i].enabled &&
                (!search[0] || ImStristr(commands[i].title, nullptr, search, nullptr) ||
                 ImStristr(commands[i].group, nullptr, search, nullptr)))
                matches.push_back(i);
        int count = int(matches.size());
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
            ImGui::PushID(i);
            if (ImGui::Selectable(Format("{}   {}", c.icon, c.title).c_str(), j == cursor, 0, {0, UI::Pixels(29)}))
                execute = i;
            ImGui::PopID();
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
            case 2:
                timelineOpen = focusTimeline = true;
                Inspect(PropertiesTab::Animation);
                solo = execute == 2;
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
            case 6:
                RequestOpen(window, appendSceneEvent);
                break;
            case 7:
                StartImageRender(ActiveView());
                break;
            case 8:
                AlignSelectedToView();
                break;
            case 9:
                AlignSelectedToView(true);
                break;
            case 10:
                DeleteSelected();
                break;
            default:
                if (execute >= scriptStart)
                {
                    auto [package, index] = scriptCommands[execute - scriptStart];
                    RunScript(*package, index);
                }
                else
                    Execute(documentActions[size_t(execute) - std::size(workspaceCommands)].command);
                break;
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
} // namespace Editor
