#include "Shaders/CameraProjection.h"
#include "Style.hpp"
#include "Workspace.hpp"
#include <imgui_internal.h>

namespace Editor
{
    void CameraView::AddProbeGizmoPass(ResourceHandle target, RendererOutputs const& out, RendererResources const& res)
    {
        probeUploads.resize(graph->GetFrameSwaps());
        graph->CreatePass(
            "Probe gizmos", RHIDeviceQueueType::Graphics, 0,
            [=](PassHandle p, Renderer* g)
            {
                auto shader = g->GetApplication()->ResolveRelativePathBase("Data/Shaders/EditorProbeGizmo.spv");
                g->BindShader(p, RHIShaderStageBits::Vertex, "vertMain", shader);
                g->BindShader(p, RHIShaderStageBits::Fragment, "fragMain", shader);
                g->BindTextureRTV(p, target,
                                  {.format = RHIResourceFormat::R8G8B8A8Unorm, .range = RHITextureSubresourceRange::Create()},
                                  RHIPipelineState::PipelineStateDesc::Attachment::Blending::GetAlphaBlending());
                constexpr auto stage = RHIPipelineStageBits::FragmentShader;
                g->BindTextureSRV(p, out.depth, "sceneDepth", stage,
                                  {.format = RHIResourceFormat::D32SignedFloat,
                                   .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
                g->BindBufferStorageRead(p, res.probeVolumeBuffer, stage, "volumes");
                g->BindBufferStorageRead(p, res.probeBuffer, stage, "probes");
                g->BindBufferUniform(p, out.globalUBO, RHIPipelineStageBits::VertexShader | stage, "globalParams");
                g->BindPushConstant(p, RHIShaderStageBits::Vertex | RHIShaderStageBits::Fragment, 0, sizeof(float4));
                g->BindVertexInput(p, {.bindings = {{{sizeof(ProbeMarker), true}}},
                                       .attributes = {{{.location = 0, .offset = offsetof(ProbeMarker, position),
                                                        .format = RHIResourceFormat::R32G32B32SignedFloat},
                                                       {.location = 1, .offset = offsetof(ProbeMarker, index),
                                                        .format = RHIResourceFormat::R32Uint}}}});
                g->PassSetRasterizerFlags(p, {.cullMode = RHIPipelineState::PipelineStateDesc::Rasterizer::CullNone},
                                          {.depthTest = false, .depthWrite = false});
            },
            [this](PassHandle p, Renderer* g, RHICommandList* cmd)
            {
                if (probeMarkers.empty())
                    return;
                g->CmdSetPipeline(p, cmd);
                g->CmdSetPushConstant(p, cmd, RHIShaderStageBits::Vertex | RHIShaderStageBits::Fragment, 0,
                                      float4(displayExtent.x, displayExtent.y, probeRadius, float(probeRow)));
                DrawGizmoQuads(p, g, cmd, probeMarkers, probeUploads);
            });
    }

    namespace
    {
        // Each lattice edge is a single wire, even across the shared faces of adjacent bricks.
        void DrawField(CameraView& view, FProbeVolume const& field, bool spheres, bool bricks, float distance)
        {
            auto& grid = field.grid;
            const uint3 n = grid.counts, cells = n - 1u;
            const float3 step = (grid.upper - grid.lower) / float3(n);
            const float3 first = grid.lower + .5f * step;
            const float3 eye(view.ubo.camPosition);
            const float limit = distance * distance;
            const auto vp = view.ubo.proj * view.ubo.view;
            const bool matrix = IsMatrixProjection(view.ubo.cameraProjection);
            const auto base = grid.Size();
            Vector<uint8_t> seen(GLOBAL_ALLOC);
            if (spheres)
                seen.resize(field.probes.size() - base);
            auto marker = [&](uint32_t id, float3 origin)
            {
                auto* v = field.visibility.empty() ? nullptr : &field.visibility[id];
                float3 p = v ? origin + v->offset : origin;
                if (dot(p - eye, p - eye) > limit)
                    return;
                if (matrix)
                {
                    auto q = vp * float4(p, 1);
                    if (q.w <= 0 || q.z < 0 || q.z > q.w || abs(q.x) > 1.1f * q.w || abs(q.y) > 1.1f * q.w)
                        return;
                }
                if (v && v->offset != float3(0))
                {
                    view.lightGizmos.push_back({origin, p, IM_COL32(255, 205, 45, 255), {}});
                    id |= 0x80000000u; // Gold rim even when the sphere covers the relocation line.
                }
                view.probeMarkers.push_back({p, v && !v->range ? ~0u : id});
            };
            auto line = [&](float3 p, int axis, ImU32 color, float scale = 1.f)
            {
                auto end = p;
                end[axis] += step[axis] * scale;
                float3 d = clamp(eye, p, end) - eye;
                if (dot(d, d) > limit)
                    return;
                if (matrix)
                {
                    auto a = vp * float4(p, 1), b = vp * float4(end, 1);
                    if ((a.z > a.w && b.z > b.w) || (a.x < -a.w && b.x < -b.w) || (a.x > a.w && b.x > b.w) ||
                        (a.y < -a.w && b.y < -b.w) || (a.y > a.w && b.y > b.w))
                        return;
                }
                view.lightGizmos.push_back({p, end, color, {0, 0, -1, 0}});
            };
            auto brickAt = [&](uint3 c)
            {
                return field.cells.empty() ? ~0u : field.cells[c.x + cells.x * (c.y + cells.y * c.z)];
            };
            // Include the preceding cell and the baker's relocation margin along each axis.
            auto bound = [&](float d)
            {
                return uint3(clamp(floor((eye + d - first) / step), float3(0), float3(cells)));
            };
            uint3 lo = bound(-distance);
            lo -= min(lo, uint3(1));
            uint3 hi = min(bound(distance) + 2u, cells);
            for (uint32_t z = lo.z; z <= hi.z; ++z)
            for (uint32_t y = lo.y; y <= hi.y; ++y)
            for (uint32_t x = lo.x; x <= hi.x; ++x)
            {
                uint3 c{x, y, z};
                float3 p = first + float3(c) * step;
                if (spheres)
                    marker(x + n.x * (y + n.y * z), p);
                if (bricks)
                    for (int a = 0; a < 3; ++a)
                        if (c[a] < cells[a])
                            line(p, a, IM_COL32(62, 159, 255, 180));
                if (any(greaterThanEqual(c, cells)))
                    continue;
                auto brick = brickAt(c);
                if (brick == ~0u)
                    continue;
                if (!field.children.empty())
                    for (uint32_t sub = 0; sub < 27; ++sub)
                    {
                        auto child = field.children[brick * 27 + sub];
                        if (child == ~0u)
                            continue;
                        auto start = p + float3(sub % 3, sub / 3 % 3, sub / 9) * (step / 3.f);
                        for (uint32_t k = 0; k < 64; ++k)
                        {
                            uint3 corner(k % 4, k / 4 % 4, k / 16);
                            auto point = start + float3(corner) * (step / 9.f);
                            auto id = field.bricks[child].index[k];
                            if (spheres && id >= base && !seen[id - base])
                            {
                                seen[id - base] = 1;
                                marker(id, point);
                            }
                            if (bricks)
                                for (int a = 0; a < 3; ++a)
                                    if (!corner[a] && (corner[(a + 1) % 3] % 3 || corner[(a + 2) % 3] % 3))
                                        line(point, a, IM_COL32(65, 242, 144, 150), 1.f / 3);
                        }
                    }
                if (spheres)
                    for (uint32_t k = 0; k < 64; ++k)
                    {
                        uint32_t id = field.bricks[brick].index[k];
                        if (id < base || seen[id - base])
                            continue;
                        seen[id - base] = 1;
                        marker(id, p + float3(k % 4, k / 4 % 4, k / 16) * (step / 3.f));
                    }
                if (bricks)
                    for (int a = 0; a < 3; ++a)
                    {
                        int b = (a + 1) % 3, d = (a + 2) % 3;
                        auto shared = [&](int axis)
                        {
                            auto neighbor = c;
                            if (!neighbor[axis])
                                return false;
                            --neighbor[axis];
                            return brickAt(neighbor) != ~0u;
                        };
                        const int beginJ = shared(b), beginK = shared(d);
                        for (int j = beginJ; j <= 3; ++j)
                        for (int k = beginK; k <= 3; ++k)
                        {
                            if (j % 3 == 0 && k % 3 == 0)
                                continue; // Already a base grid edge.
                            float3 q = p;
                            q[b] += step[b] * (j / 3.f);
                            q[d] += step[d] * (k / 3.f);
                            line(q, a, IM_COL32(255, 143, 46, 155));
                        }
                    }
            }
            // Sprites have no depth writes. Draw the nearest ones last.
            std::sort(view.probeMarkers.begin(), view.probeMarkers.end(), [eye](auto const& a, auto const& b)
                      { return dot(a.position - eye, a.position - eye) > dot(b.position - eye, b.position - eye); });
        }
    } // namespace

    bool Workspace::DrawProbeGizmos(int index, ImVec2 origin, ImVec2 size, bool hovered)
    {
        auto& view = views.at(index);
        view.probeMarkers.clear();
        auto& region = SelectedProbe();
        auto& activeProbes = region.field;
        auto row = std::ranges::find_if(publishedProbes, [&](auto& p) { return p.field == activeProbes; });
        if (scene->ProbeVisible(region) && row != publishedProbes.end() && (showProbeSpheres || showProbeBricks))
        {
            view.probeRow = uint32_t(row - publishedProbes.begin());
            view.probeRadius = UI::Pixels(probeRadius) * view.displayExtent.y / size.y;
            DrawField(view, *activeProbes, showProbeSpheres, showProbeBricks, probeDistance);
        }

        bool bounds = showProbeBounds || (region.node >= 0 && selection.ContainsNode(region.node));
        if (bounds && region.grid.lower == float3(0) && region.grid.upper == float3(0))
            FitProbeGrid();
        auto grid = scene->ProbeWorldGrid(region);
        auto& drag = probeDrag;
        auto& io = ImGui::GetIO();
        const auto id = ImGui::GetID("##probeFace");
        const bool editable = bounds && scene->ProbeVisible(region) && IsMatrixProjection(view.ubo.cameraProjection) &&
            !game && !still && !probeBake.Active() && !requestProbeBake && loads.empty() && !objectPicker.Active() &&
            view.drag == ViewportDrag::None;
        bool captured = drag.view == index;
        if (captured)
        {
            ImGui::KeepAliveID(id);
            int axis = drag.face / 2;
            bool upper = drag.face & 1;
            auto& value = (upper ? grid.upper : grid.lower)[axis];
            bool cancel = !editable || ImGui::GetActiveID() != id || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
            if (cancel)
                value = drag.start;
            else if (ImGui::IsMousePosValid())
            {
                float2 delta{io.MousePos.x - drag.mouse.x, io.MousePos.y - drag.mouse.y};
                float t = dot(delta, drag.gradient) / dot(drag.gradient, drag.gradient);
                // Invert the perspective divide along the face's world axis.
                float next = drag.start + t / std::max(.01f, 1.f - t * drag.perspective);
                value = upper ? std::max(grid.lower[axis] + .001f, next) : std::min(grid.upper[axis] - .001f, next);
            }
            if (cancel || !ImGui::IsMouseDown(0))
            {
                if (ImGui::GetActiveID() == id)
                    ImGui::ClearActiveID();
                if (scene->SetProbeWorldGrid(region, grid) && !cancel && value != drag.start)
                    RecordProbeEdit("Resize probe volume");
                drag = {};
            }
            else
                scene->SetProbeWorldGrid(region, grid);
        }
        if (!bounds)
            return captured;

        for (auto& other : scene->probeRegions)
        {
            if (!showProbeBounds || &other == &region || !scene->ProbeVisible(other))
                continue;
            auto otherGrid = scene->ProbeWorldGrid(other);
            for (int axis = 0; axis < 3; ++axis)
                for (int k = 0; k < 4; ++k)
                {
                    auto p = otherGrid.lower;
                    for (int j = 0; j < 2; ++j)
                        if (k & (1 << j))
                            p[(axis + j + 1) % 3] = otherGrid.upper[(axis + j + 1) % 3];
                    auto q = p;
                    q[axis] = otherGrid.upper[axis];
                    view.lightGizmos.push_back({p, q, IM_COL32(128, 188, 226, 105), {}});
                }
        }
        if (!scene->ProbeVisible(region) || any(lessThanEqual(grid.upper, grid.lower)))
            return captured;
        auto* draw = ImGui::GetWindowDrawList();
        auto vp = view.ubo.proj * view.ubo.view;
        float2 halfSize{.5f * size.x, -.5f * size.y};
        for (int axis = 0; axis < 3; ++axis)
        {
            int b = (axis + 1) % 3, c = (axis + 2) % 3;
            for (int k = 0; k < 4; ++k)
            {
                auto p = grid.lower;
                if (k & 1) p[b] = grid.upper[b];
                if (k & 2) p[c] = grid.upper[c];
                auto q = p;
                q[axis] = grid.upper[axis];
                view.lightGizmos.push_back({p, q, IM_COL32(80, 248, 200, 240), {}});
            }
            if (!editable)
                continue;
            for (int side = 0; side < 2; ++side)
            {
                int face = axis * 2 + side;
                float3 p = .5f * (grid.lower + grid.upper);
                p[axis] = (side ? grid.upper : grid.lower)[axis];
                auto clip = vp * float4(p, 1);
                if (clip.w <= 0 || clip.z < 0 || clip.z > clip.w)
                    continue;
                float2 ndc = float2(clip) / clip.w;
                float2 xy = (ndc - view.ubo.rasterJitterNDC) * halfSize;
                ImVec2 point{origin.x + halfSize.x + xy.x, origin.y - halfSize.y + xy.y};
                auto dir = vp[axis];
                float2 slope = (float2(dir) - ndc * dir.w) * halfSize / clip.w;
                float perspective = dir.w / clip.w;
                float scale = abs(view.ubo.proj[1][1] * halfSize.y / clip.w);
                if (length(slope) < .15f * scale)
                {
                    // End-on axes have no useful screen tangent. Separate their handles and drag vertically.
                    slope = {0, -std::max(scale, .001f)};
                    perspective = 0;
                    auto center = point;
                    point.x += UI::Pixels(side ? 14 : -14);
                    draw->AddLine(center, point, IM_COL32(80, 248, 200, 210));
                }
                const float hit = UI::Pixels(8);
                bool hot = hovered && drag.view < 0 && !io.KeyAlt && !io.WantTextInput &&
                    ImLengthSqr(io.MousePos - point) <= hit * hit;
                if (hot && ImGui::IsMouseClicked(0))
                {
                    ImGui::SetActiveID(id, ImGui::GetCurrentWindow());
                    drag = {index, face, io.MousePos, slope, p[axis], perspective};
                    captured = true;
                }
                bool active = drag.view == index && drag.face == face;
                if (hot || active)
                {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
                    ImGui::SetTooltip("%s %c   %.3f m", side ? "Max" : "Min", "XYZ"[axis], p[axis]);
                    captured = true;
                }
                float radius = UI::Pixels(hot || active ? 6 : 4);
                draw->AddCircleFilled(point, radius + UI::Pixels(1.5f), IM_COL32(10, 30, 40, 235));
                draw->AddCircleFilled(point, radius, hot || active ? IM_COL32_WHITE : IM_COL32(80, 248, 200, 255));
            }
        }
        return captured;
    }
} // namespace Editor
