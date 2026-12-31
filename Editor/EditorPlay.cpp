#include "Workspace.hpp"
#include "Style.hpp"
#include <imgui_internal.h>
#include <ImGuizmo.h>
#include <filesystem>

namespace Editor
{
    bool Workspace::CanStartPlay() const
    {
        return DocumentReady() && loads.empty() && !still && !pendingSave && !sphereDraft;
    }

    bool Workspace::StartPlay()
    {
        if (!CanStartPlay())
            return false;
        audioPreview.reset();
        FinishEdit();
        auto next = ConstructUnique<Game>(GLOBAL_ALLOC, *scene);
        String diagnostic;
        Vector<std::filesystem::path> entries(GLOBAL_ALLOC);
        for (auto& [id, package] : scripts.Packages())
        {
            auto path = std::filesystem::u8path(package->Entry()).parent_path() / "runtime.lua";
            std::error_code ec;
            if (std::filesystem::exists(path, ec))
                entries.push_back(std::move(path));
            if (ec)
                diagnostic = Format("Could not locate runtime.lua: {}", ec.message());
        }
        auto packages = std::filesystem::u8path(app->ResolveRelativePathBase("Data/Editor/Packages").c_str());
        if (!diagnostic.empty() ||
            !next->session.Start(history.Current(), entries, diagnostic, packages, library.get()))
        {
            error = diagnostic;
            LOG(Editor, LogError, "Play startup: {}", diagnostic);
            return false;
        }
        for (auto const& action : next->session.Actions())
            if (!next->keys.emplace_back().Resolve(action, error))
                return false;

        // The snapshot is from this document. Its resource rows have the same order as the resident scene.
        auto& world = next->session.world;
        for (size_t i = 0; i < world.meshes.size(); ++i)
        {
            world.meshes[i].geometry = next->binding.authored.meshes[i].geometry;
            world.meshes[i].lightmapCooked = next->binding.authored.meshes[i].lightmapCooked;
            world.meshes[i].initialUpload = false;
        }
        for (size_t i = 0; i < world.volumes.size(); ++i)
            world.volumes[i].texture = next->binding.authored.volumes[i].texture;
        auto& view = next->view;
        static_cast<CameraSettings&>(view) = views.at(focused);
        view.name = "Game";
        view.config.probeDebug = 0;
        view.BindCamera(world.cameras.empty() ? -1 : 0);
        auto& options = next->session.viewOptions;
        if (options.realtimePT)
            view.SetPipeline(device->GetCapabilities().raytracingInline ? Pipeline::Realtime : Pipeline::Raster);
        if (options.autoExposure)
        {
            view.meter.autoExposure = *options.autoExposure;
            if (*options.autoExposure)
                view.bypassPost = false;
        }
        view.SetDisplay(Display::Rendered);
        view.paused = false;
        view.sampleLimit = 0;
        for (auto const& [id, editorView] : views)
            next->savedViews.emplace(id, editorView);
        next->savedStreaming = scene->gpu->textureStreaming;
        next->savedOverlays = *this;
        next->savedAutoSync = autoSyncCameras;
        game = std::move(next);
        ShowGameTab(true);
        return true;
    }

    // The inspector and gizmo both edit at the node pivot. Rigid bodies use Jolt world space.
    void Workspace::SetPlayTransform(int index, Transform const& pivotPose, float3 parentOrigin)
    {
        auto& session = game->session;
        auto pose = scene->nodes[index].FromOrigin(pivotPose, parentOrigin);
        String diagnostic;
        if (session.HasBody(index))
            session.SetBodyPose(index, {pose.position, pose.rotation}, diagnostic);
        else
            session.SetLocalPose(index, pose, diagnostic);
        if (!diagnostic.empty()) error = std::move(diagnostic);
    }

    void Workspace::ShowGameTab(bool show)
    {
        if (!game || game->foreground == show)
            return;
        game->foreground = show;
        game->focusOnOpen = show;
        game->session.ClearInput();
        ImGuizmo::Enable(false);
        ImGuizmo::Enable(true);
        CancelPicks();
        SDL_SetWindowRelativeMouseMode(window, false);
        selectedPass = -1;
        for (auto& [id, view] : views)
        {
            view.drag = ViewportDrag::None;
            view.reset = true;
        }
        game->view.reset = true;
    }

    void Workspace::StopPlay()
    {
        if (!game)
            return;
        if (renderCamera == gameView)
            EndImageRender();
        if (pinnedView == gameView)
            pinnedView = -1;
        ShowGameTab(false);
        ImGui::ClearActiveID();
        ImGuizmo::Enable(false);
        ImGuizmo::Enable(true);
        editingLens = nullptr;
        device->WaitIdle();
        game->view.Destroy();
        for (auto& [id, view] : views)
        {
            static_cast<CameraSettings&>(view) = game->savedViews.at(id);
            view.rebuild = view.reset = true;
            view.orbitPivot.reset();
        }
        static_cast<ViewportOverlays&>(*this) = game->savedOverlays;
        autoSyncCameras = game->savedAutoSync;
        scene->gpu->textureStreaming = game->savedStreaming;
        observedRenderSettings.Capture(views.at(focused), scene->gpu->textureStreaming);
        syncedFraming.reset();
        game.reset();
        CancelPicks();
        // Play used the same dynamic geometry buffers. Upload the restored preview pose even when paused.
        for (auto& mesh : scene->meshes)
            if (mesh.Deformable())
                mesh.initialUpload = true;
        dirty = true;
    }

    bool Workspace::DrawPlayControls()
    {
        auto& session = game->session;
        if (ImGui::MenuItem(session.paused ? "Resume" : "Pause", nullptr, false, !still))
            session.paused = !session.paused;
        game->stepRequested |= ImGui::MenuItem("Step", nullptr, false, session.paused && !still);
        return ImGui::MenuItem("Stop", "Shift+F5");
    }

    void Workspace::DrawGame(double elapsed, bool visible)
    {
        auto& session = game->session;
        game->view.visible = false;
        bool stop = false;
        if (visible && ImGui::BeginMenuBar())
        {
            ImGui::TextUnformatted("Game");
            ImGui::Separator();
            stop = DrawPlayControls();
            ImGui::MenuItem("Game gizmos", nullptr, &game->showGizmos);
            ImGui::Separator();
            ImGui::Text("%.3f s", session.ticks * PlaySession::tickSeconds);
            auto actions = session.Actions();
            if (actions.size() > 1 && ImGui::BeginMenu("Controls"))
            {
                for (auto const& action : actions)
                    ImGui::Text("%s  %s", action.key.c_str(), action.label.c_str());
                ImGui::EndMenu();
            }
            else if (actions.size() == 1)
            {
                ImGui::Separator();
                ImGui::TextDisabled("%s  %s", actions.front().key.c_str(), actions.front().label.c_str());
            }
            if (!session.status.empty())
            {
                ImGui::Separator();
                ImGui::TextUnformatted(session.status.c_str());
            }
            ImGui::EndMenuBar();
        }
        if (stop)
        {
            StopPlay();
            return;
        }

        auto& v = game->view;
        if (visible)
        {
            ImGui::PushID("Game viewport");
            DrawViewport(gameView);
            ImGui::PopID();
        }
        ImRect viewport(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
        auto& io = ImGui::GetIO();
        bool focusedGame = v.visible && !still && !io.AppFocusLost && ImGui::IsWindowFocused() &&
                           !io.WantTextInput && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
        bool capture = session.viewOptions.captureMouse;
        if (GameTab() && capture && (!focusedGame || session.paused || ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
        {
            SDL_SetWindowRelativeMouseMode(window, false);
            session.ClearInput();
        }
        if (focusedGame)
        {
            for (size_t i = 0; i < game->keys.size(); ++i)
                game->keys[i].Sample(session, i);
            if (!session.paused && capture)
            {
                if (SDL_GetWindowRelativeMouseMode(window))
                    session.AddPointerDelta(relativeMotion.x, relativeMotion.y, io.MouseWheel);
                else if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
                    SDL_SetWindowRelativeMouseMode(window, true);
            }
            else if (!session.paused && ImGui::IsItemHovered())
            {
                bool drag = ImGui::IsMouseDragging(ImGuiMouseButton_Right, 0.f) &&
                            viewport.Contains(io.MouseClickedPos[ImGuiMouseButton_Right]);
                auto delta = drag ? io.MouseDelta : ImVec2{};
                session.AddPointerDelta(delta.x, delta.y, io.MouseWheel);
            }
        }
        else
            session.ClearInput();

        String diagnostic;
        // Accumulate every sample of a still against the same simulation tick.
        bool step = std::exchange(game->stepRequested, false);
        if (!still && !session.Advance(elapsed, step, diagnostic))
        {
            error = diagnostic;
            LOG(Editor, LogError, "Play stopped: {}", diagnostic);
            StopPlay();
        }
        else if (v.visible)
        {
            auto p = viewport.Min;
            auto avail = viewport.GetSize();
            if (v.graph->GetFrame())
                ImGui::GetWindowDrawList()->AddImage(v.image, p, viewport.Max);
            v.lightGizmos.clear();
            v.probeMarkers.clear();
            v.probeBlocks.clear();
            if (game->showGizmos && !still)
            {
                // Project against this frame's pose before Render builds its jittered UBO.
                PlaySession::RenderPose renderPose(&session);
                auto& frame = game->gizmos;
                Transform pose;
                auto camera = v.ResolveCamera(*scene, pose);
                frame.view = viewMatrixRHReverseZ(pose.position, pose.rotation);
                frame.projection = v.ProjectionMatrix(camera);
                frame.lens = uint32_t(camera.projection);
                frame.nearClip = camera.nearClip;
                frame.aspect = float(v.extent.x) / v.extent.y;
                ImGui::PushClipRect(p, viewport.Max, true);
                bool ok = game->session.DrawGizmos(frame, p.x, p.y, avail.x, avail.y, diagnostic);
                ImGui::PopClipRect();
                if (!ok)
                {
                    game->showGizmos = false;
                    error = diagnostic;
                    LOG(Editor, LogError, "Game gizmos disabled: {}", diagnostic);
                }
                v.gizmoLineWidth = UI::Pixels(1) * v.displayExtent.y / avail.y;
                for (auto const& line : frame.lines)
                {
                    // Negative atlas width tags game wires. The shader keeps editor wires' depth fade.
                    float4 uv{0, 0, line.depthTest ? -1.f : -2.f, 0};
                    v.lightGizmos.push_back({line.a, line.b, line.color, uv});
                }
            }
        }
    }
} // namespace Editor
