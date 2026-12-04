#include <Fonts/PlexSansIcon.h>
#include <cmath>
#include <imgui_internal.h>
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    TimelineTransport Workspace::PreviewTransport() const
    {
        if (solo && clip >= 0 && size_t(clip) < scene->clips.size())
            return {scene->clips[clip].start, scene->clips[clip].end, clipTime, playing};
        return {0, scene->Duration(), playhead, playing};
    }

    void Workspace::ApplyTransport(const TimelineTransport& state)
    {
        float& current = solo ? clipTime : playhead;
        dirty |= current != state.time;
        current = state.time;
        playing = state.playing;
    }

    void Workspace::DrawTimeline()
    {
        if (!UI::BeginPanel("Animation###Analysis"))
        {
            ImGui::End();
            return;
        }
        const int sourceClip = game ? game->session.SampledClip() : (solo ? clip : -1);
        if (ImGui::BeginMenuBar())
        {
            ImGui::BeginDisabled(bool(game));
            ImGui::BeginDisabled(scene->tracks.empty());
            if (UI::ToolbarTab(PSI_LIST_ALT "  NLA timeline", sourceClip < 0))
            {
                solo = false;
                dirty = true;
            }
            ImGui::EndDisabled();
            if (UI::ToolbarTab(PSI_PLAY_CIRCLE "  Source clips", sourceClip >= 0) && !scene->clips.empty())
            {
                solo = true;
                dirty = true;
            }
            ImGui::EndDisabled();
            ImGui::Separator();
            ImGui::TextDisabled("%s", scene->name.c_str());
            ImGui::EndMenuBar();
        }
        if (scene->clips.empty())
        {
            ImGui::TextDisabled("This scene contains no animation clips.");
            ImGui::End();
            return;
        }

        if (sourceClip >= 0)
        {
            float width = std::min(ImGui::GetContentRegionAvail().x * .25f, UI::Pixels(220));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_WindowBg));
            if (ImGui::BeginChild("Clip library", {width, 0}))
            {
                ImGui::TextUnformatted("Source clips");
                ImGui::Separator();
                for (int i = 0; i < int(scene->clips.size()); i++)
                {
                    ImGui::PushID(i);
                    ImGui::BeginDisabled(bool(game));
                    if (ImGui::Selectable(scene->clips[i].name.c_str(), sourceClip == i))
                    {
                        Inspect(PropertiesTab::Animation);
                        clip = i;
                        clipTime = scene->clips[i].start;
                        dirty = true;
                    }
                    ImGui::EndDisabled();
                    ImGui::PopID();
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleColor();
            ImGui::SameLine();
        }
        if (!ImGui::BeginChild("Transport and tracks", {0, 0}, ImGuiChildFlags_AlwaysUseWindowPadding))
        {
            ImGui::EndChild();
            ImGui::End();
            return;
        }
        float start = sourceClip >= 0 ? scene->clips[sourceClip].start : 0.f;
        float end = sourceClip >= 0 ? scene->clips[sourceClip].end : scene->Duration();
        float t = game ? game->session.SampleTime() : (sourceClip >= 0 ? clipTime : playhead);
        constexpr float fps = 24;
        auto seek = [&](float v)
        {
            auto transport = PreviewTransport();
            transport.Seek(v);
            ApplyTransport(transport);
            t = transport.time;
        };
        int frame = int(std::lround(t * fps));
        if (game)
            ImGui::Text("Frame %d", frame);
        else
        {
            if (ImGui::SmallButton(PSI_FAST_BACKWARD "##First"))
                seek(start);
            ImGui::SameLine();
            if (ImGui::SmallButton(PSI_STEP_BACKWARD "##Previous"))
                seek(t - 1 / fps);
            ImGui::SameLine();
            if (ImGui::SmallButton(playing ? PSI_PAUSE "##Play" : PSI_PLAY "##Play"))
                playing = !playing;
            ImGui::SameLine();
            if (ImGui::SmallButton(PSI_STEP_FORWARD "##Next"))
                seek(t + 1 / fps);
            ImGui::SameLine();
            ImGui::Checkbox("Loop", &loop);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(UI::Pixels(65));
            if (ImGui::DragInt("Frame", &frame, 1))
                seek(frame / fps);
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%.3f s  /  24 fps", t);
        ImGui::Separator();
        if (ImGui::BeginChild("Timeline tracks", {0, 0}))
        {
            auto* draw = ImGui::GetWindowDrawList();
            auto origin = ImGui::GetCursorScreenPos();
            float names = std::min(UI::Pixels(220), ImGui::GetContentRegionAvail().x * .22f);
            float left = origin.x + names, width = std::max(1.f, ImGui::GetContentRegionAvail().x - names - 8);
            float duration = std::max(end - start, 1 / fps),
                  height = std::max(ImGui::GetFrameHeightWithSpacing(), UI::Pixels(36));
            auto x = [&](float s) { return left + std::clamp((s - start) / duration, 0.f, 1.f) * width; };
            const float bodyBottom =
                origin.y + height * (1 + (sourceClip >= 0 ? scene->clips[sourceClip].channels.size() : scene->tracks.size()));
            draw->AddText(origin, ImGui::GetColorU32(ImGuiCol_Text), sourceClip >= 0 ? "Joint channels" : "Tracks");
            ImGui::SetCursorScreenPos({left, origin.y});
            ImGui::InvisibleButton("Scrub timeline", {width, height});
            if (!game && ImGui::IsItemActive())
                seek(start + (ImGui::GetIO().MousePos.x - left) / width * duration);
            float step = 1;
            while (width * step / (duration * fps) < UI::Pixels(54))
                step *= 2;
            for (double f = std::ceil(start * fps / step) * step; f <= std::ceil(end * fps); f += step)
            {
                float px = x(f / fps);
                draw->AddText({px + 3, origin.y}, ImGui::GetColorU32(ImGuiCol_TextDisabled),
                              Format("{:.0f}", f).c_str());
                draw->AddLine({px, origin.y + height - 4}, {px, bodyBottom},
                              ImGui::GetColorU32(ImGuiCol_TableBorderLight));
            }
            float top = origin.y + height;
            if (sourceClip >= 0)
            {
                for (auto const& c : scene->clips[sourceClip].channels)
                {
                    draw->PushClipRect({origin.x, top}, {left - 3, top + height}, true);
                    draw->AddText({origin.x, top + 3}, ImGui::GetColorU32(ImGuiCol_Text),
                                  Format("{} / {}", scene->nodes[c.node].name,
                                         c.path == ChannelPath::Rotation    ? "Rotation"
                                             : c.path == ChannelPath::Scale ? "Scale"
                                                                            : "Position")
                                      .c_str());
                    draw->PopClipRect();
                    for (float time : c.times)
                    {
                        float px = x(time), y = top + height * .5f;
                        draw->AddQuadFilled({px, y - 3}, {px + 3, y}, {px, y + 3}, {px - 3, y},
                                            ImGui::GetColorU32(ImGuiCol_PlotLines));
                    }
                    draw->AddLine({origin.x, top + height - 1}, {left + width, top + height - 1},
                                  ImGui::GetColorU32(ImGuiCol_TableBorderLight));
                    top += height;
                }
            }
            else
                for (int i = int(scene->tracks.size()) - 1; i >= 0; i--)
                {
                    auto& tr = scene->tracks[i];
                    ImGui::PushID(i);
                    ImGui::SetCursorScreenPos({origin.x, top + 2});
                    ImGui::BeginDisabled(bool(game));
                    EditValue(ImGui::Checkbox("##Mute", &tr.mute), "Mute Track", Section::Tracks);
                    ImGui::EndDisabled();
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Mute track");
                    draw->PushClipRect({origin.x + 25, top}, {left - 3, top + height}, true);
                    draw->AddText({origin.x + 27, top + 3}, ImGui::GetColorU32(ImGuiCol_Text), tr.name.c_str());
                    draw->PopClipRect();
                    for (int j = 0; j < int(tr.strips.size()); j++)
                    {
                        auto const& s = tr.strips[j];
                        float a = x(s.start), b = x(s.end);
                        if (b - a < 1)
                            continue;
                        ImVec2 p{a, top + 1}, q{b - 1, top + height - 2};
                        draw->AddRectFilled(p, q,
                                            ImGui::GetColorU32(tr.mute                        ? ImGuiCol_FrameBg
                                                                   : track == i && strip == j ? ImGuiCol_Header
                                                                                              : ImGuiCol_TableHeaderBg),
                                            2);
                        if (track == i && strip == j)
                            draw->AddRect(p, q, ImGui::GetColorU32(ImGuiCol_CheckMark), 2, 0, 2);
                        draw->PushClipRect(p, q, true);
                        draw->AddText({a + 6, top + 3}, ImGui::GetColorU32(ImGuiCol_Text),
                                      scene->clips[s.clip].name.c_str());
                        draw->PopClipRect();
                        if (s.cyclic)
                        {
                            float d = (s.clipEnd - s.clipStart) / s.rate;
                            float spacing = d * width / duration;
                            if (spacing > 5)
                                for (float px = a + spacing; px < b - 2; px += spacing)
                                    draw->AddLine({px, top + 4}, {px, q.y - 2},
                                                  ImGui::GetColorU32(ImGuiCol_TextDisabled, .65f));
                        }
                        ImGui::SetCursorScreenPos(p);
                        ImGui::PushID(j);
                        ImGui::InvisibleButton("Strip", {std::max(1.f, b - a - 1), height - 3});
                        if (ImGui::IsItemClicked())
                        {
                            Inspect(PropertiesTab::Animation);
                            track = i;
                            strip = j;
                            if (!game && clip != s.clip)
                            {
                                clip = s.clip;
                                clipTime = scene->clips[clip].start;
                            }
                        }
                        ImGui::PopID();
                    }
                    ImGui::PopID();
                    draw->AddLine({origin.x, top + height - 1}, {left + width, top + height - 1},
                                  ImGui::GetColorU32(ImGuiCol_TableBorderLight));
                    top += height;
                }
            draw->AddLine({x(t), origin.y}, {x(t), top}, ImGui::GetColorU32(ImGuiCol_CheckMark), 2);
            ImGui::SetCursorScreenPos({origin.x, top + 1});
            ImGui::Dummy({1, 1});
        }
        ImGui::EndChild();
        ImGui::EndChild();
        ImGui::End();
    }
} // namespace Editor
