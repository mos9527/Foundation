#include "Wave.hpp"
#include "Workspace.hpp"

#include <ImGuizmo.h>
#include <imgui_internal.h>

namespace Editor
{
    namespace
    {
        // Track order and strip ownership can both change on Undo, Redo or gesture cancellation.
        struct TimelineSelection
        {
            uint64_t trackID{}, stripID{};

            TimelineSelection(const SceneData& scene, int track, int strip)
            {
                if (size_t(track) < scene.tracks.size())
                {
                    auto& row = scene.tracks[track];
                    trackID = row.documentID;
                    if (size_t(strip) < row.strips.size())
                        stripID = row.strips[strip].documentID;
                }
            }

            void Restore(const SceneData& scene, int& track, int& strip) const
            {
                track = strip = -1;
                if (!trackID)
                    return;
                for (int i = 0; i < int(scene.tracks.size()); ++i)
                {
                    auto& row = scene.tracks[i];
                    if (row.documentID == trackID)
                        track = i;
                    if (!stripID)
                        continue;
                    auto found = std::ranges::find(row.strips, stripID, &Asset::Strip::documentID);
                    if (found != row.strips.end())
                    {
                        track = i;
                        strip = int(found - row.strips.begin());
                        return;
                    }
                }
            }
        };
    } // namespace

    void Workspace::ResetDocument(char const* path)
    {
        objectPicker.Cancel();
        editLabel.clear();
        editFields = 0;
        scriptGesture = false;
        animationEdit = PanelMount::Window;
        documentPath = path;
        distanceDrag.reset();
        transformStarts.clear();
        timelineChanged = true;
        bakeMode = scene->lightmap.enabled ? BakeMode::Lightmap : BakeMode::APV;
        history.Reset(*scene);
        UpdateDocumentTitle();
        history.changed = [this](DocumentEdit const& edit, ChangeOrigin origin)
        {
            for (auto const& change : edit.changes)
                if (change.section == Section::Settings && change.before && change.after)
                {
                    if (origin != ChangeOrigin::Edit && change.before->lightmap.enabled != change.after->lightmap.enabled)
                        bakeMode = scene->lightmap.enabled
                            ? (bakeMode == BakeMode::Unlit ? BakeMode::Unlit : BakeMode::Lightmap)
                            : BakeMode::APV;
                    if (change.before->renderSettings != change.after->renderSettings)
                    {
                        if (origin != ChangeOrigin::Edit)
                            RestoreRenderSettings();
                        // A post effect must not republish the scene or discard converged PT samples.
                        if (edit.changes.size() == 1 && change.fields.size() == 1)
                        {
                            UpdateDocumentTitle();
                            return;
                        }
                    }
                }
            if ((!scene->probeRegions.empty() || scene->lightmap.field) && edit.NeedsProbeSourceCheck(*scene))
            {
                if (!scene->probeRegions.empty())
                {
                    if (std::ranges::any_of(scene->probeRegions,
                                            [&](auto const& region)
                                            {
                                                auto& field = region.field;
                                                return field && !scene->MatchesProbeSource(*field);
                                            }))
                        scene->probeIssue = "Diffuse probe field is stale. Rebake after scene changes.";
                    else
                        scene->probeIssue.clear();
                }
                if (scene->lightmap.field)
                {
                    if (!scene->MatchesLightmapSource(*scene->lightmap.field, scene->lightmap.sceneHash))
                        scene->lightmapIssue = "Lightmap is stale. Rebake after scene changes.";
                    else
                        scene->lightmapIssue.clear();
                }
            }
            // A pending GPU hit refers to node indices from the submitted scene.
            if (objectPicker.ticket &&
                std::ranges::any_of(edit.changes, [](auto& c)
                                    { return c.section == Section::Nodes || c.section == Section::Components; }))
                objectPicker.Cancel();
            timelineChanged = true;
            if (std::ranges::any_of(edit.changes, [](auto& c) { return c.section == Section::Tracks; }))
            {
                if (size_t(track) >= scene->tracks.size())
                    track = strip = -1;
                else if (size_t(strip) >= scene->tracks[track].strips.size())
                    strip = -1;
                float duration = scene->Duration();
                playhead = std::min(playhead, duration);
                if (!solo && duration <= 0)
                    playing = false;
            }
            CheckLoadTargets(*scene);
            UpdateDocumentTitle();
            dirty = true;
            for (auto& [id, view] : views)
                view.reset = true;
        };
    }

    void Workspace::SyncRenderSettings(bool force)
    {
        // A split is a comparison view. Merely switching focus doesn't create an undo step.
        renderScratch.Capture(views.at(focused), scene->gpu->textureStreaming);
        if (!force && renderScratch == observedRenderSettings)
            return;
        observedRenderSettings = renderScratch;
        if (scene->renderSettings == renderScratch)
            return;
        scene->renderSettings = renderScratch;
        if (!editFields)
            editLabel = "Edit Render Settings";
        editFields |= Fields(Section::Settings);
    }

    void Workspace::RestoreRenderSettings()
    {
        auto& v = views.at(focused);
        auto documentLens = v.documentOrbitLens;
        auto currentLens = v.lens;
        Optional<Pipeline> overridePipeline;
        if (v.documentPipeline)
            overridePipeline = v.pipeline;
        scene->renderSettings.Apply(v, scene->gpu->textureStreaming, device->GetCapabilities().raytracingInline,
                                    overridePipeline);
        for (auto& [id, other] : views)
            other.blasLODError = v.blasLODError;
        // Undoing an unrelated effect should keep the optics borrowed during navigation.
        if (documentLens && *documentLens == v.lens)
        {
            v.documentOrbitLens = documentLens;
            v.lens = currentLens;
        }
        if (!v.Supports(v.display))
            v.SetDisplay(Display::Rendered);
        v.metered = {};
        v.rebuild = v.reset = true;
        selectedPass = -1;
        observedRenderSettings = scene->renderSettings;
    }

    void Workspace::UpdateDocumentTitle()
    {
        auto name = documentPath.empty() ? StringView(scene->name) : StringView(documentPath);
        auto slash = name.find_last_of("/\\");
        if (slash != StringView::npos)
            name.remove_prefix(slash + 1);
        SDL_SetWindowTitle(window, Format("{}{} - Foundation Editor", name, history.Modified() ? " *" : "").c_str());
    }

    void Workspace::Edited(char const* label, SectionMask fields, bool trackedTransform)
    {
        if (game)
        {
            game->session.needsPublish = true;
            return;
        }
        if (!editFields)
            editLabel = label;
        transformsOnly = trackedTransform && (!editFields || transformsOnly);
        if (fields & (Fields(Section::Tracks) | Fields(Section::Components) | Fields(Section::Clips)))
            timelineChanged = true;
        editFields |= fields;
        dirty = true;
    }

    void Workspace::EditValue(bool changed, char const* label, Section section)
    {
        if (changed)
            Edited(label, Fields(section));
    }

    void Workspace::BeginTransform(int i, char const* label, bool gizmo)
    {
        Edited(label, Fields(Section::Nodes), true);
        auto it = std::ranges::lower_bound(transformStarts, i, {}, &TransformStart::index);
        if (it != transformStarts.end() && it->index == i)
        {
            it->gizmo &= gizmo;
            return;
        }
        if (transformStarts.empty())
            gizmoPress = ImGui::GetIO().MouseClickedPos[ImGuiMouseButton_Left];
        auto const& n = scene->nodes[i];
        transformStarts.insert(it, {i, n.documentID, n.rest,
                                    {n.animationTranslationOffset, n.animationRotationOffset, n.animationScaleFactor},
                                    gizmo});
    }

    void Workspace::FinishEdit()
    {
        bool sparse = transformsOnly && editFields == Fields(Section::Nodes);
        Vector<int> nodes(GLOBAL_ALLOC);
        if (!transformStarts.empty())
        {
            if (sparse)
                nodes.reserve(transformStarts.size());
            auto near = [](float3 a, float3 b) { return glm::all(glm::epsilonEqual(a, b, 1e-6f)); };
            auto pointer = ImGui::GetIO().MousePos;
            bool atOrigin = std::abs(pointer.x - gizmoPress.x) < .5f && std::abs(pointer.y - gizmoPress.y) < .5f;
            for (auto const& start : transformStarts)
            {
                if (size_t(start.index) >= scene->nodes.size() || scene->nodes[start.index].documentID != start.id)
                {
                    editFields = allFields;
                    sparse = false;
                    continue;
                }
                if (sparse)
                    nodes.push_back(start.index);
                if (!start.gizmo)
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
            transformStarts.clear();
        }
        if (sparse && !nodes.empty())
            history.CommitTransforms(*scene, std::move(editLabel), nodes);
        else if (editFields)
            history.Commit(*scene, std::move(editLabel), editFields);
        editFields = 0;
        scriptGesture = false;
        animationEdit = PanelMount::Window;
    }

    void Workspace::CancelEdit()
    {
        if (!editFields)
            return;
        bool restoreRender = scene->renderSettings != history.Current()[size_t(Section::Settings)][0]->renderSettings;
        editFields = 0;
        scriptGesture = false;
        animationEdit = PanelMount::Window;
        transformStarts.clear();
        distanceDrag.reset();
        RestoreDocument(history.Current(), 0);
        if (restoreRender)
            RestoreRenderSettings();
    }

    void Workspace::FinishGesture()
    {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            suppressDrag = false;
        if (!editFields)
            return;
        if ((animationEdit != PanelMount::Window && animationEditFrame != ImGui::GetFrameCount()) ||
            ImGui::IsKeyPressed(ImGuiKey_Escape, false))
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
        SyncRenderSettings(true);
        FinishEdit();
        std::error_code ec;
        auto destination = std::filesystem::absolute(std::filesystem::u8path(path), ec).parent_path();
        if (ec) { error = Format("Invalid document path: {}", ec.message()); return; }
        auto current = std::filesystem::absolute(std::filesystem::u8path(documentPath.c_str()), ec).parent_path();
        bool newProject = !ec && !std::filesystem::equivalent(current, destination, ec);
        if (ec) { error = Format("Cannot resolve the project directory: {}", ec.message()); return; }
        if (newProject && !loads.empty()) { error = "Finish importing before switching projects."; return; }
        auto snapshot = history.Current();
        Vector<ScriptComponent> portableComponents(GLOBAL_ALLOC);
        SharedPtr<ProjectLibrary> target;
        if (newProject)
        {
            SceneData detached;
            if (!DecodeDocument(snapshot, detached)) { error = "Could not create portable document."; return; }
            for (auto& mesh : detached.meshes) mesh.assetID.clear();
            for (auto& texture : detached.textures) texture.assetID.clear();
            for (auto& c : detached.components)
                if (c.type == "AudioPlayer")
                {
                    if (!EmbedAudio(c, library.get(), error)) return;
                }
                else if (c.type == "LuaBehaviour" && !c.scriptAsset.empty())
                {
                    if (!library->ReadScript(c.scriptAsset, c.scriptName, c.scriptSource, error))
                        return;
                    c.scriptAsset.clear();
                }
            if (library && !library->ReadModules(detached.modules, error)) return;
            target = ProjectLibrary::Open(path, "Assets", true, error);
            if (!target || !target->ImportEmbeddedAssets(detached, error))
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
                scene->modules.clear();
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
            TimelineSelection selected(*scene, track, strip);
            if (ApplyPropertyEdit(*scene, *history.Step(redo), redo))
            {
                selected.Restore(*scene, track, strip);
                history.Accept(redo);
            }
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
        HashMap<uint32_t, Mesh*> resident(GLOBAL_ALLOC);
        for (auto& old : scene->meshes)
            resident.emplace(old.geometry.index, &old);
        for (auto& mesh : data.meshes)
        {
            auto it = resident.find(mesh.geometry.index);
            if (it == resident.end() || it->second->geometry.version != mesh.geometry.version)
                continue;
            auto& old = *it->second;
            mesh.initialUpload = old.initialUpload;
            mesh.lightmapCooked = old.lightmapCooked;
            mesh.packed = std::move(old.packed);
            mesh.palette = std::move(old.palette);
            mesh.cachedWeights = std::move(old.cachedWeights);
            mesh.morphed = std::move(old.morphed);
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
            HashMap<uint64_t, int> live(GLOBAL_ALLOC);
            for (int i : data.order)
                live.emplace(data.nodes[i].documentID, i);
            selection.RemapNodes([&](int old)
            {
                auto it = live.find(scene->nodes[old].documentID);
                return it == live.end() ? -1 : it->second;
            });
        }
        TimelineSelection(*scene, track, strip).Restore(data, track, strip);
        clip = std::max(0, remap(scene->clips, data.clips, clip));
        if (data.clips.empty())
            solo = playing = false;
        if (activeMaterial >= int(data.materials.size()))
            activeMaterial = -1;
        editingLens = nullptr;
        CancelPicks();
        data.nextMotionID = std::max(data.nextMotionID, scene->nextMotionID);
        data.assetFolder = scene->assetFolder;
        timelineChanged = true;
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
            HashMap<uint64_t, Mesh const*> meshes(GLOBAL_ALLOC);
            for (auto const& m : scene->meshes)
                meshes.emplace(m.documentID, &m);
            for (size_t i = 0; i < data.meshes.size(); ++i)
            {
                auto& m = data.meshes[i];
                auto it = meshes.find(m.documentID);
                if (it != meshes.end() && it->second->source == m.source && it->second->skin == m.skin)
                {
                    m.geometry = it->second->geometry;
                    m.lightmapCooked = it->second->lightmapCooked;
                    load->geometry[i].retained = true;
                }
            }
            HashMap<uint64_t, Pair<FTexture const*, TextureHandle>> images(GLOBAL_ALLOC);
            for (size_t i = 0; i < scene->textures.size(); ++i)
                images.emplace(scene->textures[i].documentID,
                               Pair{scene->textures[i].image.get(), scene->textureHandles[i]});
            for (auto const& v : scene->volumes)
                images.emplace(v.documentID, Pair{v.density.get(), v.texture});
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
            load->retainedLightmapMeshes = scene->lightmapMeshes;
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
