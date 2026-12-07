#include "Workspace.hpp"

#include <ImGuizmo.h>
#include <imgui_internal.h>

namespace Editor
{
    void Workspace::ResetDocument(char const* path)
    {
        editLabel.clear();
        editFields = 0;
        scriptGesture = false;
        documentPath = path;
        distanceDrag.reset();
        gizmoStart.clear();
        history.Reset(*scene);
        UpdateDocumentTitle();
        history.changed = [this](DocumentEdit const&, ChangeOrigin)
        {
            CheckLoadTargets(*scene);
            UpdateDocumentTitle();
            dirty = true;
            for (auto& [id, view] : views)
                view.reset = true;
        };
    }

    void Workspace::UpdateDocumentTitle()
    {
        auto name = documentPath.empty() ? StringView(scene->name) : StringView(documentPath);
        auto slash = name.find_last_of("/\\");
        if (slash != StringView::npos)
            name.remove_prefix(slash + 1);
        SDL_SetWindowTitle(window, Format("{}{} - Foundation Editor", name, history.Modified() ? " *" : "").c_str());
    }

    void Workspace::Edited(char const* label, SectionMask fields)
    {
        if (game)
        {
            game->session.needsPublish = true;
            return;
        }
        if (!editFields)
            editLabel = label;
        editFields |= fields;
        dirty = true;
    }

    void Workspace::EditValue(bool changed, char const* label, Section section)
    {
        if (changed)
            Edited(label, Fields(section));
    }

    void Workspace::RememberGizmoPose(int i)
    {
        if (gizmoStart.empty())
            gizmoPress = ImGui::GetIO().MouseClickedPos[ImGuiMouseButton_Left];
        auto const& n = scene->nodes[i];
        gizmoStart.push_back({i, n.documentID, n.rest,
                              {n.animationTranslationOffset, n.animationRotationOffset, n.animationScaleFactor}});
    }

    void Workspace::FinishEdit()
    {
        if (!gizmoStart.empty())
        {
            auto near = [](float3 a, float3 b) { return glm::all(glm::epsilonEqual(a, b, 1e-6f)); };
            auto pointer = ImGui::GetIO().MousePos;
            bool atOrigin = std::abs(pointer.x - gizmoPress.x) < .5f && std::abs(pointer.y - gizmoPress.y) < .5f;
            for (auto const& start : gizmoStart)
            {
                if (size_t(start.index) >= scene->nodes.size() || scene->nodes[start.index].documentID != start.id)
                    continue;
                auto& node = scene->nodes[start.index];
                auto& pose = node.rest;
                if (atOrigin || (near(pose.position, start.rest.position) && near(pose.scale, start.rest.scale) &&
                                 (glm::length(pose.rotation - start.rest.rotation) < 1e-6f ||
                                  glm::length(pose.rotation + start.rest.rotation) < 1e-6f)))
                {
                    pose = start.rest;
                    node.animationTranslationOffset = start.offsets.position;
                    node.animationRotationOffset = start.offsets.rotation;
                    node.animationScaleFactor = start.offsets.scale;
                    dirty = true;
                }
            }
            gizmoStart.clear();
        }
        if (editFields)
            history.Commit(*scene, std::move(editLabel), editFields);
        editFields = 0;
        scriptGesture = false;
    }

    void Workspace::CancelEdit()
    {
        if (!editFields)
            return;
        editFields = 0;
        scriptGesture = false;
        gizmoStart.clear();
        distanceDrag.reset();
        RestoreDocument(history.Current(), 0);
    }

    void Workspace::FinishGesture()
    {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            suppressDrag = false;
        if (!editFields)
            return;
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        {
            suppressDrag = ImGui::IsMouseDown(ImGuiMouseButton_Left);
            ImGuizmo::Enable(false);
            ImGuizmo::Enable(true);
            ImGui::ClearActiveID();
            CancelEdit();
        }
        else if (!ImGui::IsAnyItemActive() && !ImGuizmo::IsUsing())
            FinishEdit();
    }

    String Workspace::CommandLabel(DocumentCommand cmd) const
    {
        bool redo = cmd == DocumentCommand::Redo;
        String label = documentActions[size_t(cmd)].name;
        if (redo || cmd == DocumentCommand::Undo)
            if (auto* step = history.Step(redo))
                label += " " + step->label;
        return label;
    }

    bool Workspace::DocumentReady() const
    {
        return scene && library && !documentPath.empty() && !game && !viewCheckpoint &&
            std::none_of(loads.begin(), loads.end(), [](auto const& load)
                         { return load->kind == AssetLoad::Kind::Restore || load->kind == AssetLoad::Kind::Open; });
    }

    bool Workspace::CanExecute(DocumentCommand cmd) const
    {
        if (!DocumentReady())
            return false;
        if (cmd == DocumentCommand::Cook)
            return !cookJob.IsValid();
        if (cmd == DocumentCommand::SaveAs)
            return loads.empty();
        if (cmd == DocumentCommand::Undo || cmd == DocumentCommand::Redo)
            return !editFields && history.Step(cmd == DocumentCommand::Redo);
        return true;
    }

    void Workspace::SaveDocument(char const* path)
    {
        FinishEdit();
        std::error_code ec;
        auto destination = std::filesystem::absolute(std::filesystem::u8path(path), ec).parent_path();
        if (ec) { error = Format("Invalid document path: {}", ec.message()); return; }
        auto current = std::filesystem::absolute(std::filesystem::u8path(documentPath.c_str()), ec).parent_path();
        bool newProject = !ec && !std::filesystem::equivalent(current, destination, ec);
        if (ec) { error = Format("Cannot resolve the project directory: {}", ec.message()); return; }
        if (newProject && !loads.empty()) { error = "Finish importing before switching projects."; return; }
        auto snapshot = history.Current();
        std::vector<ScriptComponent> portableComponents;
        std::shared_ptr<ProjectLibrary> target;
        if (newProject)
        {
            SceneData detached;
            if (!DecodeDocument(snapshot, detached)) { error = "Could not create portable document."; return; }
            for (auto& mesh : detached.meshes) mesh.assetID.clear();
            for (auto& texture : detached.textures) texture.assetID.clear();
            for (auto& c : detached.components)
                if (c.type == "LuaBehaviour" && !c.scriptAsset.empty())
                {
                    if (!library->ReadScript(c.scriptAsset, c.scriptName, c.scriptSource, error))
                        return;
                    c.scriptAsset.clear();
                }
            target = ProjectLibrary::Open(path, "Assets", true, error);
            if (!target || !target->ImportEmbeddedScripts(detached.components, error))
                return;
            portableComponents = detached.components;
            detached.environmentAsset.clear();
            uint64_t next = 1;
            CaptureDocument(detached, next, snapshot,
                            Fields(Section::Meshes) | Fields(Section::Textures) | Fields(Section::Settings) |
                                Fields(Section::Components));
        }
        if (SaveDocumentFile(path, snapshot, error, newProject ? String{"Assets"} : scene->assetFolder))
        {
            error.clear();
            documentPath = path;
            if (newProject)
            {
                library = std::move(target);
                ++documentGeneration;
                selectedAsset.clear();
                selectedPart.clear();
                expandedAssets.clear();
                shownAssets.reset();
                scene->components = std::move(portableComponents);
                scene->assetFolder = "Assets";
                scene->environmentAsset.clear();
                for (auto& m : scene->meshes) m.assetID.clear();
                for (auto& t : scene->textures) t.assetID.clear();
                // Undo records from the old library may contain IDs unavailable in the new project.
                ResetDocument(path);
            }
            history.MarkSaved();
            UpdateDocumentTitle();
            LOG(Editor, LogInfo, "Saved document {}", documentPath);
        }
        else
            LOG(Editor, LogError, "Could not save document {}: {}", path, error);
    }

    void Workspace::CookScene(char const* path)
    {
        FinishEdit();
        cookError.clear();
        LOG(Editor, LogInfo, "Cooking desktop scene {}", path);
        cookJob = importJobs->CreateJob("Cook desktop scene",
                                        [this, path = String(path), snapshot = history.Current(), project = library]
                                        {
                                            if (CookDesktopScene(path.c_str(), snapshot, cookError, project.get()))
                                            {
                                                LOG(Editor, LogInfo, "Cooked desktop scene {}", path);
                                            }
                                            else
                                            {
                                                LOG(Editor, LogError, "Could not cook {}: {}", path, cookError);
                                            }
                                        });
    }

    template <bool cook>
    static void SDLCALL SceneDestination(void* document, char const* const* list, int)
    {
        if (!list || !*list)
            return;
        SDL_Event event{};
        event.type = SDL_EVENT_USER;
        event.user.code = cook ? cookSceneEvent : saveDocumentEvent;
        String path = *list;
        if (!(cook ? IsCookedScenePath(path.c_str()) : IsDocumentPath(path.c_str())))
            path += cook ? ".fscn" : ".fndoc";
        event.user.data1 = SDL_strdup(path.c_str());
        event.user.data2 = document;
        if (!SDL_PushEvent(&event))
            SDL_free(event.user.data1);
    }

    void Workspace::Execute(DocumentCommand cmd)
    {
        if (!CanExecute(cmd))
            return;
        if (cmd == DocumentCommand::Undo || cmd == DocumentCommand::Redo)
        {
            bool redo = cmd == DocumentCommand::Redo;
            if (ApplyPropertyEdit(*scene, *history.Step(redo), redo))
                history.Accept(redo);
            else
                RestoreDocument(history.Destination(redo), redo ? 1 : -1);
            return;
        }
        if (cmd == DocumentCommand::Save && !documentPath.empty())
        {
            String path = documentPath;
            SaveDocument(path.c_str());
            return;
        }
        static constexpr SDL_DialogFileFilter documents{"Foundation document", "fndoc"};
        static constexpr SDL_DialogFileFilter scenes{"Cooked desktop scene", "fscn"};
        bool cook = cmd == DocumentCommand::Cook;
        String path = documentPath.empty() ? "Untitled.fndoc" : documentPath;
        if (cook)
            path = path.substr(0, path.find_last_of('.')) + ".fscn";
        SDL_ShowSaveFileDialog(cook ? SceneDestination<true> : SceneDestination<false>,
                               reinterpret_cast<void*>(uintptr_t(documentGeneration)), window,
                               cook ? &scenes : &documents, 1, path.c_str());
    }

    void Workspace::DocumentShortcuts()
    {
        // Dear ImGui maps its logical Ctrl modifier to Command with macOS behaviors enabled.
        auto& io = ImGui::GetIO();
        if (io.WantTextInput || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
            return;
        auto pressed = [](ImGuiKeyChord chord) { return ImGui::IsKeyChordPressed(chord); };
        for (auto const& action : documentActions)
            if ((action.chord && pressed(action.chord)) ||
                (action.alternate && !io.ConfigMacOSXBehaviors && pressed(action.alternate)))
                Execute(action.command);
    }

    void Workspace::DrawDocumentMenu(StringView menu)
    {
        for (auto const& action : documentActions)
        {
            if (action.menu != menu)
                continue;
            auto shortcut = ImGui::GetIO().ConfigMacOSXBehaviors ? action.macShortcut : action.shortcut;
            if (ImGui::MenuItem(CommandLabel(action.command).c_str(), shortcut, false, CanExecute(action.command)))
                Execute(action.command);
        }
    }

    void Workspace::InstallDocument(SceneData&& data)
    {
        std::unordered_map<uint32_t, Mesh*> resident;
        for (auto& old : scene->meshes)
            resident.emplace(old.geometry.index, &old);
        for (auto& mesh : data.meshes)
        {
            auto it = resident.find(mesh.geometry.index);
            if (it == resident.end() || it->second->geometry.version != mesh.geometry.version)
                continue;
            auto& old = *it->second;
            mesh.initialUpload = old.initialUpload;
            mesh.packed = std::move(old.packed);
            mesh.palette = std::move(old.palette);
        }
        // Resolve workspace selections against the incoming IDs before replacing the authoring arrays.
        auto remap = [](auto const& old, auto const& fresh, int index)
        {
            if (index < 0 || size_t(index) >= old.size())
                return -1;
            auto id = old[index].documentID;
            auto it = std::find_if(fresh.begin(), fresh.end(), [&](auto const& item) { return item.documentID == id; });
            return it == fresh.end() ? -1 : int(it - fresh.begin());
        };
        for (auto& [id, v] : views)
        {
            v.sceneCamera = remap(scene->cameras, data.cameras, v.sceneCamera);
            v.lastSceneCamera = remap(scene->cameras, data.cameras, v.lastSceneCamera);
            v.pressedGizmoNode = -1;
            v.reset = true;
        }
        if (!selection.rows.empty())
        {
            std::unordered_map<uint64_t, int> live;
            for (int i : data.order)
                live.emplace(data.nodes[i].documentID, i);
            selection.RemapNodes([&](int old)
            {
                auto it = live.find(scene->nodes[old].documentID);
                return it == live.end() ? -1 : it->second;
            });
        }
        int nextTrack = remap(scene->tracks, data.tracks, track);
        strip = nextTrack < 0 ? -1 : remap(scene->tracks[track].strips, data.tracks[nextTrack].strips, strip);
        track = nextTrack;
        clip = std::max(0, remap(scene->clips, data.clips, clip));
        if (data.clips.empty())
            solo = playing = false;
        if (activeMaterial >= int(data.materials.size()))
            activeMaterial = -1;
        editingLens = nullptr;
        CancelPicks();
        data.nextMotionID = std::max(data.nextMotionID, scene->nextMotionID);
        data.assetFolder = scene->assetFolder;
        static_cast<SceneData&>(*scene) = std::move(data);
        dirty = true;
    }

    void Workspace::RestoreDocument(DocumentImage const& image, int direction, String label)
    {
        SceneData data;
        if (!DecodeDocument(image, data))
            return;
        // Resource changes use the existing staged uploader. Ordinary property edits keep residency.
        bool same = data.meshes.size() == scene->meshes.size() && data.textures.size() == scene->textures.size() &&
            data.volumes.size() == scene->volumes.size() && data.environmentMap == scene->environmentMap;
        for (size_t i = 0; same && i < data.meshes.size(); ++i)
            same = data.meshes[i].documentID == scene->meshes[i].documentID &&
                data.meshes[i].source == scene->meshes[i].source && data.meshes[i].skin == scene->meshes[i].skin;
        for (size_t i = 0; same && i < data.textures.size(); ++i)
            same = data.textures[i].image == scene->textures[i].image;
        for (size_t i = 0; same && i < data.volumes.size(); ++i)
            same = data.volumes[i].density == scene->volumes[i].density;
        if (!same)
        {
            auto load = ConstructUnique<AssetLoad>(GLOBAL_ALLOC, AssetLoad::Kind::Restore, "Document history");
            load->keepEnvironment = data.environmentMap == scene->environmentMap;
            load->geometry.resize(data.meshes.size());
            std::unordered_map<uint64_t, Mesh const*> meshes;
            for (auto const& m : scene->meshes)
                meshes.emplace(m.documentID, &m);
            for (size_t i = 0; i < data.meshes.size(); ++i)
            {
                auto& m = data.meshes[i];
                auto it = meshes.find(m.documentID);
                if (it != meshes.end() && it->second->source == m.source && it->second->skin == m.skin)
                {
                    m.geometry = it->second->geometry;
                    load->geometry[i].retained = true;
                }
            }
            std::unordered_map<uint64_t, std::pair<FTexture const*, TextureHandle>> images;
            for (size_t i = 0; i < scene->textures.size(); ++i)
                images.emplace(scene->textures[i].documentID,
                               std::pair{scene->textures[i].image.get(), scene->textureHandles[i]});
            for (auto const& v : scene->volumes)
                images.emplace(v.documentID, std::pair{v.density.get(), v.texture});
            auto retain = [&](uint64_t id, FTexture const* image)
            {
                auto it = images.find(id);
                load->retainedTextures.push_back(it != images.end() && it->second.first == image ? it->second.second
                                                                                                 : TextureHandle{});
            };
            for (auto const& t : data.textures)
                retain(t.documentID, t.image.get());
            for (auto const& v : data.volumes)
                retain(v.documentID, v.density.get());
            load->data = std::move(data);
            load->historyDirection = direction;
            load->restoreLabel = std::move(label);
            StartLoad(std::move(load));
            return;
        }
        for (size_t i = 0; i < data.meshes.size(); ++i)
            data.meshes[i].geometry = scene->meshes[i].geometry;
        for (size_t i = 0; i < data.volumes.size(); ++i)
            data.volumes[i].texture = scene->volumes[i].texture;
        InstallDocument(std::move(data));
        CheckLoadTargets(*scene);
        if (direction)
            history.Accept(direction > 0);
        else if (!label.empty())
            history.Commit(*scene, std::move(label), allFields);
    }
} // namespace Editor
