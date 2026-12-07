#include <imgui_internal.h>
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    void Workspace::FocusTimeline(uint64_t id)
    {
        if (id != timelinePlayer)
        {
            track = strip = -1;
            timelinePlayer = id;
            if (!game && id)
                solo = false;
            dirty = true;
        }
        if (!game && !solo)
        {
            auto* state = previewPlayers.Find(id);
            playing = state && state->playing;
            playhead = state ? float(state->time) : 0.f;
            loop = state && state->loop;
        }
    }

    void Workspace::SyncTimeline()
    {
        if (!game && timelineChanged)
        {
            previewPlayers.Sync(*scene, true);
            timelineChanged = false;
        }
        uint64_t id = timelinePlayer;
        if (!scene->Player(id))
        {
            timelinePinned = false;
            id = 0;
        }
        int selected = selection.PrimaryNode();
        uint64_t owner = size_t(selected) < scene->nodes.size() ? scene->nodes[selected].documentID : 0;
        for (auto& c : scene->components)
            if (c.type == "Timeline")
            {
                if (!id)
                    id = c.documentID;
                if (!timelinePinned && !editFields && c.owner == owner)
                    id = c.documentID;
            }
        FocusTimeline(id);
    }

    TimelineTransport Workspace::PreviewTransport() const
    {
        if (solo && clip >= 0 && size_t(clip) < scene->clips.size())
            return {scene->clips[clip].start, scene->clips[clip].end, clipTime, playing, loop};
        auto* p = scene->Player(timelinePlayer);
        auto it = previewPlayers.clocks.find(timelinePlayer);
        return {0,
                p ? scene->Duration(p->timeline.sequence) : 0.f,
                playhead,
                playing,
                loop,
                it != previewPlayers.clocks.end() && it->second.contributing,
                p ? p->timeline.offset : 0.f};
    }

    void Workspace::ApplyTransport(const TimelineTransport& state)
    {
        float& current = solo ? clipTime : playhead;
        dirty |= current != state.time;
        current = state.time;
        playing = state.playing;
        loop = state.looping;
        if (!solo)
            if (auto* clock = previewPlayers.Find(timelinePlayer))
            {
                if (float(clock->time) != current)
                    clock->time = current;
                if (playing && !clock->playing && clock->time >= clock->duration)
                    clock->time = 0;
                clock->playing = playing;
                clock->loop = loop;
                bool contributing = state.contributing || playing;
                dirty |= clock->contributing != contributing;
                clock->contributing = contributing;
            }
    }

    void Workspace::DrawAnimationMount(PanelMount mount)
    {
        auto* package = scripts.Find(PackageID::Timeline);
        auto panels = package ? package->Panels() : std::span<ScriptPanel>{};
        auto it = std::ranges::find(panels, mount, &ScriptPanel::mount);
        if (it == panels.end() || it->faulted || package->TimelineFaulted())
        {
            ImGui::TextDisabled("Timeline unavailable. See Console.");
            if (ImGui::Button("Reload Timeline"))
                LoadScript(app->ResolveRelativePathBase("Data/Editor/Packages/Timeline/editor.lua").c_str(),
                           PackageID::Timeline);
            return;
        }

        auto ctx = ScriptState();
        ctx.readOnly = !DocumentReady() || still || suppressDrag || (editFields && animationEdit != mount);
        int source = game ? game->session.SampledClip() : (solo ? clip : -1);
        auto* live = game ? game->session.players.Find(timelinePlayer) : nullptr;
        ctx.animation = TimelineView{.clip = source >= 0 ? source : clip,
                                     .track = track,
                                     .strip = strip,
                                     .solo = source >= 0,
                                     .live = bool(game),
                                     .paused = game && game->session.paused,
                                     .bones = bones,
                                     .time = live ? float(live->time)
                                         : game   ? game->session.SampleTime()
                                                  : (solo ? clipTime : playhead),
                                     .filter = mount == PanelMount::AnimationProperties ? propertySearch.data() : "",
                                     .player = timelinePlayer,
                                     .pinned = timelinePinned,
                                     .status = !live || !live->contributing ? "Stopped"
                                         : live->playing                    ? "Playing"
                                                                            : "Paused"};
        std::string diagnostic;
        ImGui::PushID(it->id.c_str());
        bool ok = package->DrawImmediate(size_t(it - panels.begin()), ctx, history, diagnostic);
        ImGui::PopID();
        if (!ok)
        {
            it->faulted = true;
            if (animationEdit == mount)
                CancelEdit();
            LOG(Editor, LogError, "Timeline panel failed: {}", diagnostic);
            ImGui::TextDisabled("Timeline error. See Console.");
            return;
        }

        auto& view = *ctx.animation;
        if (view.inspect)
        {
            Inspect(PropertiesTab::Animation);
            track = view.track;
            strip = view.strip;
        }
        bones = view.bones;
        timelinePinned = view.pinned;
        if (view.switchPlayer)
        {
            FocusTimeline(view.player);
            return;
        }
        if (game)
            return;
        if (ctx.transport)
            ApplyTransport(*ctx.transport);
        dirty |= solo != view.solo || clip != view.clip || view.resetClip;
        if (solo != view.solo)
        {
            solo = view.solo;
            if (solo)
                playing = false;
            else
                FocusTimeline(timelinePlayer);
        }
        clip = view.clip;
        if (view.resetClip)
            clipTime = scene->clips[clip].start;

        if (view.change == TimelineView::Change::Drop)
        {
            auto asset = library->Find(view.asset);
            auto* part = asset && asset->catalog ? asset->catalog->Find(view.part) : nullptr;
            if (!part || part->type != PartType::Clip)
            {
                error = "This take is no longer available. Refresh Assets and try again.";
                return;
            }
            auto path = library->Source(*asset);
            auto load = ConstructUnique<AssetLoad>(GLOBAL_ALLOC, AssetLoad::Kind::ProjectImport, path.c_str());
            load->projectAsset = asset;
            load->modelPart = view.part;
            load->bindClip = true;
            load->targetID = view.root;
            load->drop = {view.player, scene->tracks[view.editTrack].documentID, view.root, view.value.start};
            StartLoad(std::move(load));
            return;
        }
        if (view.change == TimelineView::Change::Cancel)
        {
            if (animationEdit == mount)
                CancelEdit();
        }
        else if (view.Structural())
        {
            // Publish IDs before another panel reads the new rows this frame.
            FinishEdit();
            auto fields = Fields(Section::Tracks);
            using Change = TimelineView::Change;
            if (view.change == Change::AddTrack && !view.player)
            {
                // Creating the first track in an empty document also creates its player.
                int node = selection.PrimaryNode();
                if (node < 0)
                {
                    node = int(scene->nodes.size());
                    scene->nodes.push_back({.name = "Timeline", .documentID = history.AllocateID()});
                    scene->order.push_back(node);
                    fields |= Fields(Section::Nodes) | Fields(Section::Order);
                }
                auto& c = scene->components.emplace_back();
                c.type = "Timeline";
                c.owner = scene->nodes[node].documentID;
                c.documentID = history.AllocateID();
                c.timeline.sequence = history.AllocateID();
                timelinePlayer = view.player = c.documentID;
                fields |= Fields(Section::Components);
            }
            if (view.change == Change::Unique || view.change == Change::Sequence || view.change == Change::Slot)
            {
                fields |= Fields(Section::Components);
                track = strip = -1;
            }
            auto* label = view.Apply(*scene, view.change == Change::Unique ? history.AllocateID() : 0);
            if (label)
                history.Commit(*scene, label, fields);
            SyncTimeline();
        }
        else if (auto* label = view.Apply(*scene))
        {
            Edited(label, Fields(view.change == TimelineView::Change::Player ? Section::Components : Section::Tracks));
            scriptGesture = true;
            animationEdit = mount;
        }
        if (animationEdit == mount)
            animationEditFrame = ImGui::GetFrameCount();
    }

    void Workspace::DrawTimeline()
    {
        // Existing layouts predate this dock tab. Keep a user's subsequent undock or move.
        if (auto* assets = ImGui::FindWindowSettingsByID(ImHashStr("Assets")); assets && assets->DockId)
            ImGui::SetNextWindowDockID(assets->DockId, ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize({UI::Pixels(720), UI::Pixels(280)}, ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("Timeline", &timelineOpen, ImGuiWindowFlags_MenuBar))
        {
            if (auto* package = scripts.Find(PackageID::Timeline))
                for (auto& panel : package->Panels())
                    if (panel.mount == PanelMount::Timeline)
                        panel.ui.Cancel();
            ImGui::End();
            return;
        }
        DrawAnimationMount(PanelMount::Timeline);
        ImGui::End();
    }
} // namespace Editor
