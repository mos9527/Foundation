#include "Workspace.hpp"
#include <imgui_internal.h>
#include <ImGuizmo.h>
#include <filesystem>

namespace Editor
{
    bool Workspace::CanStartPlay() const
    {
        return !game && scene && loads.empty() && !viewCheckpoint && !still && !pendingSave && !sphereDraft;
    }

    bool Workspace::StartPlay()
    {
        if (!CanStartPlay())
            return false;
        FinishEdit();
        auto next = std::make_unique<Game>(*scene);
        std::string entry, diagnostic;
        if (scripts)
        {
            auto path = std::filesystem::u8path(scripts->Entry()).parent_path() / "runtime.lua";
            std::error_code ec;
            if (std::filesystem::exists(path, ec))
            {
                auto utf8 = path.u8string();
                entry.assign(reinterpret_cast<const char*>(utf8.data()), utf8.size());
            }
            if (ec)
                diagnostic = "Could not locate runtime.lua: " + ec.message();
        }
        auto packages = std::filesystem::u8path(app->ResolveRelativePathBase("Data/Editor/Packages").c_str());
        if (!diagnostic.empty() ||
            !next->session.Start(history.Current(), entry.empty() ? nullptr : entry.c_str(), diagnostic, packages,
                                 library.get()))
        {
            error = diagnostic.c_str();
            LOG(Editor, LogError, "Play startup: {}", diagnostic);
            return false;
        }
        for (auto const& action : next->session.Actions())
        {
            int key = ImGuiKey_Tab;
            while (key < ImGuiKey_GamepadStart && action.key != ImGui::GetKeyName(ImGuiKey(key)))
                ++key;
            if (key == ImGuiKey_GamepadStart)
            {
                error = Format("Unknown Play key '{}' for action '{}'.", action.key, action.name);
                return false;
            }
            next->keys.push_back(ImGuiKey(key));
        }

        // The snapshot is from this document. Its resource rows have the same order as the resident scene.
        auto& world = next->session.world;
        for (size_t i = 0; i < world.meshes.size(); ++i)
        {
            world.meshes[i].geometry = next->binding.authored.meshes[i].geometry;
            world.meshes[i].initialUpload = false;
        }
        for (size_t i = 0; i < world.volumes.size(); ++i)
            world.volumes[i].texture = next->binding.authored.volumes[i].texture;
        auto& view = next->view;
        static_cast<CameraSettings&>(view) = views.at(focused);
        view.name = "Game";
        view.BindCamera(world.cameras.empty() ? -1 : 0);
        view.SetDisplay(Display::Rendered);
        view.paused = false;
        view.sampleLimit = 0;
        for (auto const& [id, editorView] : views)
            next->savedViews.emplace(id, editorView);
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
        std::string diagnostic;
        if (session.HasBody(index))
            session.SetBodyPose(index, {pose.position, pose.rotation}, diagnostic);
        else
            session.SetLocalPose(index, pose, diagnostic);
        if (!diagnostic.empty()) error = diagnostic.c_str();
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
        syncedFraming.reset();
        game.reset();
        CancelPicks();
        // Play used the same GPU skin buffers. Upload the restored preview pose even when paused.
        for (auto& mesh : scene->meshes)
            if (mesh.skin >= 0)
                mesh.palette.clear();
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

        if (visible && !still && !ImGui::GetIO().AppFocusLost && ImGui::IsWindowFocused() && !ImGui::GetIO().WantTextInput &&
            !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
            for (size_t i = 0; i < game->keys.size(); ++i)
                session.SetInput(i, ImGui::IsKeyDown(game->keys[i]), ImGui::IsKeyPressed(game->keys[i], false));
        else
            session.ClearInput();

        std::string diagnostic;
        // Accumulate every sample of a still against the same simulation tick.
        bool step = std::exchange(game->stepRequested, false);
        if (!still && !session.Advance(elapsed, step, diagnostic))
        {
            error = diagnostic.c_str();
            LOG(Editor, LogError, "Play stopped: {}", diagnostic);
            StopPlay();
        }
        else if (visible)
        {
            ImGui::PushID("Game viewport");
            DrawViewport(gameView);
            ImGui::PopID();
        }
    }
} // namespace Editor
