#include "Shaders/CameraProjection.h"
#include "Style.hpp"
#include "Workspace.hpp"
#include <imgui_internal.h>

namespace Editor
{
    void CameraView::AddLightGizmoPass(ResourceHandle target, RendererOutputs const& out, ResourceHandle sampler,
                                       Scene const& scene)
    {

        auto* pool = scene.gpu->GetTexture2DPool();
        lightGizmoUploads.resize(graph->GetFrameSwaps());
        graph->CreatePass(
            "Light gizmos", RHIDeviceQueueType::Graphics, 0,
            [=, this](PassHandle p, Renderer* g)
            {
                BindOverlay(p, g, target, "Data/Shaders/EditorLightGizmo.spv");
                g->BindTextureSRV(p, out.depth, "sceneDepth", RHIPipelineStageBits::FragmentShader,
                                  {.format = RHIResourceFormat::D32SignedFloat,
                                   .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
                g->BindTextureSampler(p, sampler, "atlasSampler");
                g->BindDescriptorSetRead(p, "textures", pool->GetDescriptorSetLayout());
                g->BindBufferUniform(p, out.globalUBO,
                                     RHIPipelineStageBits::VertexShader | RHIPipelineStageBits::FragmentShader,
                                     "globalParams");
                g->BindPushConstant(p, RHIShaderStageBits::Vertex | RHIShaderStageBits::Fragment, 0, sizeof(LightGizmoPush));
                g->BindVertexInput(p,
                                   {.bindings = {{{sizeof(LightGizmo), true}}},
                                    .attributes = {{
                                        {.location = 0,
                                         .offset = offsetof(LightGizmo, a),
                                         .format = RHIResourceFormat::R32G32B32SignedFloat},
                                        {.location = 1,
                                         .offset = offsetof(LightGizmo, b),
                                         .format = RHIResourceFormat::R32G32B32SignedFloat},
                                        {.location = 2,
                                         .offset = offsetof(LightGizmo, color),
                                         .format = RHIResourceFormat::R8G8B8A8Unorm},
                                        {.location = 3,
                                         .offset = offsetof(LightGizmo, uv),
                                         .format = RHIResourceFormat::R32G32B32A32SignedFloat},
                                    }}});
                g->PassSetRasterizerFlags(p, {.cullMode = RHIPipelineState::PipelineStateDesc::Rasterizer::CullNone},
                                          {.depthTest = false, .depthWrite = false});
            },
            [this, pool, atlas = scene.sceneIconTexture](PassHandle p, Renderer* g, RHICommandList* cmd)
            {
                if (lightGizmos.empty())
                    return;
                g->CmdSetPipeline(p, cmd);
                g->CmdBindDescriptorSet(p, cmd, "textures", pool->GetDescriptorSet());
                g->CmdSetPushConstant(p, cmd, RHIShaderStageBits::Vertex | RHIShaderStageBits::Fragment, 0,
                                      LightGizmoPush{gizmoIconRadius, gizmoLineWidth, atlas, float2(displayExtent.x, displayExtent.y)});
                DrawGizmoInstances(p, g, cmd, lightGizmos, lightGizmoUploads);
            });
    }

    bool Workspace::DrawSunArc(CameraView& view, SunArc arc, bool hovered)
    {
        auto* draw = ImGui::GetWindowDrawList();
        auto* node = arc.hdri ? nullptr : &scene->nodes[arc.node];
        auto& field = *scene->probes.field;
        auto center = arc.center;
        const float radius = UI::Pixels(arc.hdri ? 78 : 94);
        const ImU32 shadow = IM_COL32(24, 19, 12, 200);
        const ImU32 gold = IM_COL32(255, 198, 68, 255);
        auto project = [&](float3 d)
        {
            // The HDRI has no world-space anchor. Show longitude relative to the baked
            // midpoint in a top-down dial so the arc stays editable from any camera.
            if (arc.hdri)
            {
                auto c = field.sunCenter;
                float a = std::atan2(c.x * d.z - c.z * d.x, c.x * d.x + c.z * d.z);
                return ImVec2(center.x + radius * std::sin(a), center.y - radius * std::cos(a));
            }
            float3 v = mat3(view.ubo.view) * d;
            return ImVec2(center.x + radius * v.x, center.y - radius * v.y);
        };
        auto sample = [&](float t) { return project(field.SunDirection(field.sunHalfArc * t)); };
        if (arc.hdri)
        {
            draw->AddCircleFilled(center, radius + UI::Pixels(10), IM_COL32(18, 22, 26, 145));
            draw->AddCircle(center, radius, IM_COL32(216, 226, 234, 72));
            auto label = Format("HDRI Sun  {:.1f} deg", scene->environmentAzimuth);
            auto extent = ImGui::CalcTextSize(label.c_str());
            draw->AddText({center.x - extent.x * .5f, center.y + UI::Pixels(14)}, IM_COL32_WHITE, label.c_str());
        }
        // The five marked directions correspond to the response slots in ECSProbeTrace.
        constexpr int segments = 64;
        ImVec2 points[segments + 1];
        for (int i = 0; i <= segments; ++i)
            points[i] = sample(2.f * i / segments - 1.f);
        draw->AddPolyline(points, segments + 1, shadow, 0, UI::Pixels(4));
        draw->AddPolyline(points, segments + 1, gold, 0, UI::Pixels(2));
        for (int i = 0; i <= segments; i += segments / 4)
        {
            float r = UI::Pixels(i == segments / 2 ? 4 : 3);
            draw->AddCircleFilled(points[i], r + UI::Pixels(1), shadow);
            draw->AddCircleFilled(points[i], r, gold);
        }

        const auto direction = arc.hdri ? scene->EnvironmentSunDirection() : -normalize(float3(node->world[2]));
        float angle = field.ProjectSunAngle(direction);
        auto handle = project(field.SunDirection(angle));
        auto actual = project(direction);
        bool projected = distance(field.SunDirection(angle), direction) > .0001f;
        auto& io = ImGui::GetIO();
        const float hit = UI::Pixels(10);
        mat3 parent = !node || node->parent < 0 ? mat3(1) : mat3(scene->nodes[node->parent].world);
        const bool editable = !game && !still && !playing && !BakeModeLocked() && loads.empty() &&
            !objectPicker.Active() && view.drag == ViewportDrag::None && !suppressDrag &&
            (!node || (determinant(parent) != 0.f && node->pose.scale.z != 0.f));
        ImGui::PushID(arc.node);
        ImGuiID id = ImGui::GetID("##sunArc");
        ImGui::PopID();
        bool active = ImGui::GetActiveID() == id;
        bool hot = editable && hovered && !io.KeyAlt && !io.WantTextInput && !ImGui::IsAnyItemActive() &&
            (ImLengthSqr(io.MousePos - handle) <= hit * hit ||
             (projected && ImLengthSqr(io.MousePos - actual) <= hit * hit));
        if (hot && ImGui::IsMouseClicked(0))
        {
            ImGui::SetActiveID(id, ImGui::GetCurrentWindow());
            sunDrag = {node ? node->pose.rotation : quat{}, angle, io.MousePos - handle};
            active = true;
        }
        if (active)
        {
            ImGui::KeepAliveID(id);
            bool cancel = !editable || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
            if (!cancel && ImGui::IsMousePosValid() && ImGui::IsMouseDragPastThreshold(0, UI::Pixels(1)))
            {
                // Fit to the displayed curve, not a screen polar angle. For edge-on views prefer
                // the nearby branch when two parts of the projected arc overlap.
                auto mouse = io.MousePos - sunDrag.offset;
                float best = FLT_MAX;
                for (int i = 0; i < segments; ++i)
                {
                    ImVec2 edge = points[i + 1] - points[i], delta = mouse - points[i];
                    float t = std::clamp(ImDot(edge, delta) / std::max(ImLengthSqr(edge), 1e-8f), 0.f, 1.f);
                    float candidate = (2.f * (float(i) + t) / segments - 1.f) * field.sunHalfArc;
                    float change = candidate - sunDrag.angle;
                    float score = ImLengthSqr(delta - edge * t) + .01f * change * change;
                    if (score < best)
                    {
                        best = score;
                        angle = candidate;
                    }
                }
                sunDrag.angle = angle;
                handle = project(field.SunDirection(angle));
                projected = false;
                if (arc.hdri)
                {
                    auto target = field.SunDirection(angle);
                    // Stay on the nearest equivalent turn when crossing the longitude seam.
                    float delta = std::atan2(direction.x * target.z - direction.z * target.x,
                                             direction.x * target.x + direction.z * target.z);
                    scene->environmentAzimuth = std::fmod(scene->environmentAzimuth + degrees(delta), 360.f);
                    Edited("Rotate HDRI Along Baked Arc", Fields(Section::Settings));
                }
                else
                {
                    // Solve in parent space so a scaled parent or mirrored local Z doesn't skew the aim.
                    auto axis = float3(0, 0, node->pose.scale.z < 0 ? 1.f : -1.f);
                    auto target = normalize(inverse(parent) * field.SunDirection(angle));
                    auto pose = node->pose;
                    pose.rotation = normalize(quat(sunDrag.rotation * axis, target) * sunDrag.rotation);
                    BeginTransform(arc.node, "Aim Sun Along Baked Arc", true);
                    node->AlignPose(pose);
                }
            }
            if (cancel || !ImGui::IsMouseDown(0))
                ImGui::ClearActiveID();
        }
        if (projected)
        {
            // The real direction stays independent until the user drags the handle.
            draw->AddLine(center, actual, shadow, UI::Pixels(3));
            draw->AddLine(center, actual, gold, UI::Pixels(1.5f));
            draw->AddCircleFilled(actual, UI::Pixels(4), shadow);
            draw->AddCircleFilled(actual, UI::Pixels(3), gold);
        }
        auto ink = IM_COL32(83, 247, 196, 255);
        auto r = UI::Pixels(hot || active ? 8 : 6);
        draw->AddLine(center, handle, shadow, UI::Pixels(3));
        draw->AddLine(center, handle, ink, UI::Pixels(1.5f));
        draw->AddCircle(handle, r, shadow, 24, UI::Pixels(4));
        draw->AddCircle(handle, r, ink, 24, UI::Pixels(2));
        if (hot || active)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
            ImGui::SetTooltip("Sun bounce  %+.1f deg%s\n%s", degrees(angle), projected ? " (projected)" : "",
                              arc.hdri ? "Drag to rotate the HDRI and its sun." : "Drag to aim the sun along the baked arc.");
        }
        return hot || active;
    }

    int Workspace::DrawSceneGizmos(CameraView& view, ImVec2 origin, ImVec2 size, bool hovered, SunArc& sun)
    {
        const int selected = selection.PrimaryNode();
        view.lightGizmos.clear();
        const float2 renderScale{float(view.displayExtent.x) / size.x, float(view.displayExtent.y) / size.y};
        view.gizmoLineWidth = renderScale.y;
        auto const& field = scene->probes.field;
        bool sunArc = view.bakeMode == BakeMode::APV && field && !field->sun.empty() && !scene->gpu->ProbeSunUnavailable();
        if (sunArc && field->AzimuthSun() && scene->environmentMap && scene->useEnvironmentMap &&
            scene->environmentSun.diameter > 0 && size.x > UI::Pixels(215) && size.y > UI::Pixels(260) &&
            (showProbes || propertiesTab == PropertiesTab::Environment || showProbeBounds || showProbeSpheres || showProbeBricks || showProbeOccupancy))
            sun = {-1, {origin.x + size.x - UI::Pixels(106), origin.y + size.y - UI::Pixels(117)}, true};
        if (!showLights && !showCameras && !showVolumes && !showProbeBounds && !objectPicker.Active())
            return -1;
        auto* draw = ImGui::GetWindowDrawList();
        const auto projection = view.ubo.displayProjection;
        auto projectView = [&](float3 p, ImVec2& point)
        {
            float2 ndc;
            if (!IsMatrixProjection(projection))
            {
                if ((IsMatrixProjection(view.ubo.cameraProjection) ? -p.z : length(p)) < view.ubo.zNear)
                    return false;
                ndc = ProjectLensDirection(normalize(p), projection, view.ubo.displayTanHalfFov,
                                           float(view.extent.x) / view.extent.y);
            }
            else
            {
                auto q = view.ubo.proj * float4(p, 1);
                if (-p.z < view.ubo.zNear || q.z < 0)
                    return false;
                ndc = float2(q) / q.w - view.ubo.rasterJitterNDC;
            }
            point = {origin.x + (.5f + .5f * ndc.x) * size.x, origin.y + (.5f - .5f * ndc.y) * size.y};
            return true;
        };
        auto projectLight = [&](float3 world, ImVec2& point)
        {
            auto p = float3(view.ubo.view * float4(world, 1));
            if (projection != view.ubo.cameraProjection &&
                (std::abs(p.x) > -p.z * view.ubo.cameraTanHalfFov.x ||
                 std::abs(p.y) > -p.z * view.ubo.cameraTanHalfFov.y))
                return false;
            return projectView(p, point);
        };

        const float r = UI::Pixels(18);
        view.gizmoIconRadius = r * renderScale;
        float closest = FLT_MAX;
        int hit = -1;
        for (auto const& entry : scene->lights)
        {
            auto const& n = scene->nodes[entry.node];
            if (!showLights || !n.visible)
                continue;
            auto const& light = entry.light;
            auto type = light.flags & kGSLightTypeMask;
            if (type < kGSLightTypeDirectional || type > kGSLightTypeRect)
                continue;
            auto center = float3(n.world[3]);
            ImVec2 screen;
            if (!projectLight(center, screen))
                continue;
            bool highlighted = selection.ContainsNode(entry.node);
            auto color = ImGui::GetColorU32(highlighted ? ImGuiCol_CheckMark : ImGuiCol_Text);
            auto line = [&](float3 a, float3 b)
            {
                view.lightGizmos.push_back({a, b, color, {}});
            };
            auto ring = [&](float3 pos, float3 u, float3 v)
            {
                float3 prev = pos + u;
                for (int i = 1; i <= 32; ++i)
                {
                    float phi = two_pi<float>() * i / 32;
                    float3 next = pos + std::cos(phi) * u + std::sin(phi) * v;
                    line(prev, next);
                    prev = next;
                }
            };
            float3 x = float3(n.world[0]), y = float3(n.world[1]), z = -normalize(float3(n.world[2]));
            if (sunArc && !field->AzimuthSun() && scene->IsProbeSun(entry) && length(float3(n.world[2])) > 0 &&
                (highlighted || showProbes || showProbeBounds || showProbeSpheres || showProbeBricks || showProbeOccupancy))
                sun = {entry.node, screen};
            if (type == kGSLightTypePoint)
                ring(center, float3(view.ubo.inverseView[0]) * light.params.x,
                     float3(view.ubo.inverseView[1]) * light.params.x);
            else if (type == kGSLightTypeSpot)
            {
                auto tip = center + z * .7f;
                float radius = .7f * std::tan(std::acos(std::clamp(light.params.z, .05f, 1.f)));
                x = normalize(x) * radius;
                y = normalize(y) * radius;
                ring(tip, x, y);
                for (auto offset : {x, -x, y, -y})
                    line(center, tip + offset);
            }
            else
            {
                x *= light.params.x;
                y *= light.params.y;
                if (type == kGSLightTypeDisk)
                    ring(center, x, y);
                if (type == kGSLightTypeRect)
                {
                    line(center - x - y, center + x - y);
                    line(center + x - y, center + x + y);
                    line(center + x + y, center - x + y);
                    line(center - x + y, center - x - y);
                }
                line(center, center + z * .7f);
            }
            float3 rgb = max(light.color, float3(0));
            float peak = std::max({rgb.x, rgb.y, rgb.z});
            rgb = peak > 0 ? rgb / peak : float3(1);
            ImU32 tint = ImGui::GetColorU32(ImVec4(rgb.x, rgb.y, rgb.z, highlighted ? 1.f : .85f));
            auto uv = SceneIconAtlas::UV(lightSceneIcons[type], 2 * view.gizmoIconRadius.y);
            view.lightGizmos.push_back({center, center, tint, {uv.x, uv.y, uv.z, uv.w}});
            if (entry.node == selected)
                draw->AddText({screen.x + r + UI::Pixels(3), screen.y - ImGui::GetTextLineHeight() * .5f}, color,
                              n.name.c_str());
            auto mouse = ImGui::GetIO().MousePos;
            float dx = mouse.x - screen.x, dy = mouse.y - screen.y;
            float depth = distance(center, float3(view.ubo.camPosition));
            if (hovered && std::abs(dx) <= r && std::abs(dy) <= r && depth < closest)
            {
                hit = entry.node;
                closest = depth;
            }
        }
        auto drawEdge = [&](float3 a, float3 b, float depth, int node, bool highlight, bool drawLine = true)
        {
            if (IsMatrixProjection(view.ubo.cameraProjection))
            {
                float z = -view.ubo.zNear;
                if (a.z > z && b.z > z)
                    return;
                if (a.z > z || b.z > z)
                {
                    float3 clipped = mix(a, b, (z - a.z) / (b.z - a.z));
                    clipped.z = z;
                    (a.z > z ? a : b) = clipped;
                }
            }
            ImVec2 p, q;
            if (!projectView(a, p) || !projectView(b, q) ||
                (projection == uint32_t(CameraProjection::Panoramic) && std::abs(p.x - q.x) > size.x * .5f))
                return;
            auto color = ImGui::GetColorU32(highlight ? ImGuiCol_CheckMark : ImGuiCol_Text);
            if (drawLine)
                draw->AddLine(p, q, color, UI::Pixels(highlight ? 2.f : 1.f));
            if (node >= 0 && hovered && depth < closest)
            {
                auto mouse = ImGui::GetIO().MousePos;
                float2 delta{q.x - p.x, q.y - p.y}, offset{mouse.x - p.x, mouse.y - p.y};
                float t = std::clamp(dot(offset, delta) / std::max(dot(delta, delta), 1e-6f), 0.f, 1.f);
                if (length(offset - t * delta) <= UI::Pixels(5))
                {
                    hit = node;
                    closest = depth;
                }
            }
        };
        // Use the existing viewport selection path. ProbeGizmos draws the depth-tested lines.
        if (view.bakeMode == BakeMode::APV && showProbeBounds && hovered)
            for (auto& region : scene->probeRegions)
            {
                if (region.node < 0 || !scene->ProbeVisible(region))
                    continue;
                scene->ProbeWorldGrid(region).ForEachEdge([&](float3 p, float3 q)
                {
                    drawEdge(float3(view.ubo.view * float4(p, 1)), float3(view.ubo.view * float4(q, 1)),
                             distance(.5f * (p + q), float3(view.ubo.camPosition)), region.node, false, false);
                });
            }
        if (showVolumes)
            for (auto const& volume : scene->volumes)
            {
                auto const& node = scene->nodes[volume.node];
                if (!node.visible)
                    continue;
                auto modelView = view.ubo.view * node.world;
                auto lo = volume.medium.boundsMin, hi = volume.medium.boundsMax;
                float depth = length(float3(modelView * float4((lo + hi) * .5f, 1)));
                float3 corners[8];
                for (int i = 0; i < 8; ++i)
                    corners[i] = modelView * float4(i & 1 ? hi.x : lo.x, i & 2 ? hi.y : lo.y, i & 4 ? hi.z : lo.z, 1);
                for (int i = 0; i < 8; ++i)
                    for (int bit : {1, 2, 4})
                        if (!(i & bit))
                            drawEdge(corners[i], corners[i | bit], depth, volume.node, selection.ContainsNode(volume.node));
            }
        auto drawCamera = [&](Transform pose, SceneCamera const& camera, float aspect, int node, bool selectedCamera)
        {
            float depth = distance(pose.position, float3(view.ubo.camPosition));
            if (depth <= view.ubo.zNear)
                return;
            pose.scale = float3(1);
            auto modelView = view.ubo.view * pose.Matrix();
            auto edge = [&](float3 start, float3 end)
            { drawEdge(modelView * float4(start, 1), modelView * float4(end, 1), depth, node, selectedCamera); };
            float tanHalf = std::tan(camera.fov * .5f);
            float d = .65f / std::max(1.f, tanHalf * std::max(aspect, 1.f));
            float h = d * tanHalf, w = h * aspect;
            float3 corners[] = {{-w, -h, -d}, {w, -h, -d}, {w, h, -d}, {-w, h, -d}};
            for (int j = 0; j < 4; ++j)
            {
                if (camera.projection == int(CameraProjection::Orthographic))
                {
                    float3 nearCorner(float2(corners[j]), 0);
                    edge(nearCorner, corners[j]);
                    edge(nearCorner, float3(float2(corners[(j + 1) % 4]), 0));
                }
                else
                    edge(float3(0), corners[j]);
                edge(corners[j], corners[(j + 1) % 4]);
            }
            float3 top{0, h * 1.5f, -d};
            edge({-w * .32f, h, -d}, top);
            edge(top, {w * .32f, h, -d});
        };
        for (int i = 0; showCameras && i < int(scene->cameras.size()); ++i)
        {
            auto const& camera = scene->cameras[i];
            auto const& node = scene->nodes[camera.node];
            if (node.visible && view.sceneCamera != i)
                drawCamera(Transform::FromMatrix(node.world), camera, size.x / size.y, camera.node,
                           selection.ContainsNode(camera.node));
        }
        if (showCameras && views.size() > 1)
            for (auto const& [id, source] : views)
                if (&source != &view && source.sceneCamera < 0)
                {
                    Transform pose;
                    auto camera = source.ResolveCamera(*scene, pose);
                    auto aspect = source.extent.y ? float(source.extent.x) / source.extent.y : size.x / size.y;
                    drawCamera(pose, camera, aspect, -1, id == focused);
                }
        if (objectPicker.Active())
        {
            // The ID buffer cannot hit empty transforms or joints inside a skinned mesh.
            Vector<bool> represented(scene->nodes.size(), false, GLOBAL_ALLOC);
            auto mark = [&](const auto& entries)
            {
                for (const auto& entry : entries)
                    represented[entry.node] = true;
            };
            mark(scene->instances);
            mark(scene->lights);
            mark(scene->cameras);
            mark(scene->volumes);
            if (hit >= 0 && !objectPicker.Allows(scene->nodes[hit].documentID))
                hit = -1;
            float best = hit >= 0 ? 0.f : UI::Pixels(8);
            ImVec2 highlight{};
            bool marker = false;
            for (int i : scene->order)
            {
                auto& node = scene->nodes[i];
                if (!node.visible || (!node.joint && represented[i]) || !objectPicker.Allows(node.documentID))
                    continue;
                ImVec2 point;
                if (!projectLight(float3(node.world[3]), point))
                    continue;
                draw->AddCircle(point, UI::Pixels(4), IM_COL32(0, 0, 0, 190), 12, UI::Pixels(3));
                draw->AddCircle(point, UI::Pixels(4), ImGui::GetColorU32(ImGuiCol_Text), 12, UI::Pixels(1.5f));
                auto mouse = ImGui::GetIO().MousePos;
                float d = std::hypot(mouse.x - point.x, mouse.y - point.y);
                if (hovered && d < best)
                {
                    best = d;
                    hit = i;
                    highlight = point;
                    marker = true;
                }
            }
            if (marker)
                draw->AddCircleFilled(highlight, UI::Pixels(5), ImGui::GetColorU32(ImGuiCol_CheckMark));
            if (hovered)
            {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                const char* hint = objectPicker.rejected ? "No eligible object here. Try again." : "Pick an object";
                if (hit >= 0)
                    hint = scene->nodes[hit].name.c_str();
                ImGui::SetTooltip("%s\nEsc or right-click to cancel", hint);
            }
        }
        else if (hit >= 0)
            ImGui::SetTooltip("%s", scene->nodes[hit].name.c_str());
        return hit;
    }
} // namespace Editor
