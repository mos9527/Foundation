#include "Shaders/CameraProjection.h"
#include "Style.hpp"
#include "Workspace.hpp"
#include <imgui_internal.h>

namespace Editor
{
    const char* ProbeMetricUnavailable(int mode, const FProbeDebug* debug)
    {
        if (!debug)
            return "Select a visible volume baked in this Editor session.";
        if (IsProbeSurfaceMetric(mode) && debug->surfaces.empty())
            return "Rebake with Retain surface cache diagnostics enabled.";
        if ((mode == ProbeCacheReuse || mode == ProbeCacheUncertainty) && !debug->invCellSize)
            return "Rebake with the diffuse surface cache enabled.";
        if (mode == ProbePilotRSE && (debug->probeRSE.empty() || debug->targetCacheRSE <= 0))
            return "Rebake with adaptive training and the Per-probe RSE criterion.";
        return nullptr;
    }

    // Normalize for the shared palette. Negative values are missing estimates.
    static float ProbeHeatValue(int mode, const FProbeDebug& data, uint32_t id, uint32_t budget)
    {
        const auto& probe = data.probes[id];
        if (!probe.samples)
            return -1.f;
        switch (mode)
        {
        case ProbeSamples: return float(probe.samples) / budget;
        case ProbeCacheReuse: return probe.reuse;
        case ProbeGatherUncertainty: return probe.gatherError;
        case ProbeCacheUncertainty: return probe.cacheError;
        case ProbePilotRSE:
            return data.probeRSE[id] < 0 ? -1.f : data.probeRSE[id] / (2 * data.targetCacheRSE);
        default: return -1.f;
        }
    }

    void CameraView::AddProbeMetricPass(RendererOutputs& out, RendererResources const& res)
    {
        auto* r = graph.get();
        const bool surface = IsProbeSurfaceMetric(config.probeDebug);
        auto& data = *probeMetrics;
        struct Push
        {
            uint32_t mode, count;
            float scale;
        };
        Push pc{config.probeDebug, uint32_t(data.probes.size()), float(metricBudget)};
        const void* records = data.probes.data();
        size_t stride = sizeof(FProbeDebug::Probe);
        if (surface)
        {
            pc.count = uint32_t(data.surfaces.size());
            pc.scale = data.invCellSize;
            records = data.surfaces.data();
            stride = sizeof(FProbeDebug::Surface);
        }
        else if (config.probeDebug == ProbePilotRSE)
        {
            pc.mode = 0; // A scalar per probe, normalized by scale during lookup.
            pc.count = uint32_t(data.probeRSE.size());
            pc.scale = 2 * data.targetCacheRSE;
            records = data.probeRSE.data();
            stride = sizeof(float);
        }
        const size_t bytes = pc.count * stride;
        metricUpload = r->GetDevice()->CreateBuffer({.resource = {.heap = RHIDeviceHeapType::Upload,
                                                                  .hostAccess = RHIResourceHostAccess::WriteOnly,
                                                                  .coherent = true},
                                                     .usage = RHIBufferUsageBits::StorageBuffer,
                                                     .size = bytes});
        std::memcpy(metricUpload->Map(), records, bytes);
        auto buffer = r->CreateResource("Selected bake diagnostics", metricUpload.Get());
        auto format = RHIResourceFormat::R8G8B8A8Unorm;
        out.debugOutput = r->CreateResource(
            "Probe heatmap",
            RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                           .extent = {out.extent.x, out.extent.y, 1},
                           .format = format});
        r->CreatePass(
            "Probe heatmap", RHIDeviceQueueType::Graphics, 0,
            [=](PassHandle pass, Renderer* g)
            {
                constexpr auto stage = RHIPipelineStageBits::ComputeShader;
                auto range = RHITextureSubresourceRange::Create();
                g->BindShader(pass, RHIShaderStageBits::Compute, "main",
                              g->GetApplication()->ResolveRelativePathBase("Data/Shaders/EditorProbeMetrics.spv"));
                g->BindPushConstant(pass, RHIShaderStageBits::Compute, 0, sizeof(Push));
                g->BindBufferStorageRead(pass, buffer, stage, "measurements");
                g->BindBufferStorageRead(pass, res.probeSpatial, stage, "spatial");
                g->BindBufferStorageRead(pass, res.probeVolumeBuffer, stage, "volumes");
                g->BindBufferUniform(pass, out.globalUBO, stage, "globalParams");
                g->BindTextureSRV(pass, out.normalMetallic, "RT1", stage,
                                  {.format = RHIResourceFormat::A2B10G10R10Unorm, .range = range});
                g->BindTextureSRV(pass, out.instanceID, "ids", stage,
                                  {.format = RHIResourceFormat::R32Uint, .range = range});
                g->BindTextureSRV(pass, out.depth, "depth", stage,
                                  {.format = RHIResourceFormat::D32SignedFloat,
                                   .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
                g->BindTextureUAV(pass, out.debugOutput, "ambient", stage, {.format = format, .range = range});
            },
            [=](PassHandle pass, Renderer* g, RHICommandList* cmd)
            {
                g->CmdSetPipeline(pass, cmd);
                g->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, 0, pc);
                g->CmdDispatch(pass, cmd, {out.extent.x, out.extent.y, 1});
            });
    }

    void CameraView::AddProbeBlockPass(ResourceHandle target, RendererOutputs const& out)
    {
        blockUploads.resize(graph->GetFrameSwaps());
        graph->CreatePass(
            "Probe occupancy", RHIDeviceQueueType::Graphics, 0,
            [=, this](PassHandle p, Renderer* g)
            {
                BindOverlay(p, g, target, "Data/Shaders/EditorProbeOccupancy.spv");
                g->BindTextureSRV(p, out.depth, "sceneDepth", RHIPipelineStageBits::FragmentShader,
                                  {.format = RHIResourceFormat::D32SignedFloat,
                                   .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
                g->BindBufferUniform(p, out.globalUBO,
                                     RHIPipelineStageBits::VertexShader | RHIPipelineStageBits::FragmentShader,
                                     "globalParams");
                g->BindPushConstant(p, RHIShaderStageBits::Vertex | RHIShaderStageBits::Fragment, 0, sizeof(ProbeBlockPush));
                g->BindVertexInput(
                    p, {.bindings = {{{sizeof(ProbeBlock), true}}},
                        .attributes = {{{.location = 0, .offset = offsetof(ProbeBlock, center),
                                         .format = RHIResourceFormat::R32G32B32A32SignedFloat},
                                        {.location = 1, .offset = offsetof(ProbeBlock, color),
                                         .format = RHIResourceFormat::R8G8B8A8Unorm},
                                        {.location = 2, .offset = offsetof(ProbeBlock, faces),
                                         .format = RHIResourceFormat::R32Uint}}}});
                g->PassSetRasterizerFlags(p, {.cullMode = RHIPipelineState::PipelineStateDesc::Rasterizer::CullNone},
                                          {.depthTest = false, .depthWrite = false});
            },
            [this](PassHandle p, Renderer* g, RHICommandList* cmd)
            {
                if (probeBlocks.empty()) return;
                g->CmdSetPipeline(p, cmd);
                g->CmdSetPushConstant(p, cmd, RHIShaderStageBits::Vertex | RHIShaderStageBits::Fragment, 0, blockPush);
                DrawGizmoInstances(p, g, cmd, probeBlocks, blockUploads, 36);
            });
    }

    void CameraView::AddProbeGizmoPass(ResourceHandle target, RendererOutputs const& out, RendererResources const& res)
    {
        probeUploads.resize(graph->GetFrameSwaps());
        auto probeSampler = graph->CreateSampler({});
        graph->CreatePass(
            "Probe gizmos", RHIDeviceQueueType::Graphics, 0,
            [=, this](PassHandle p, Renderer* g)
            {
                BindOverlay(p, g, target, "Data/Shaders/EditorProbeGizmo.spv");
                constexpr auto stage = RHIPipelineStageBits::FragmentShader;
                g->BindTextureSRV(p, out.depth, "sceneDepth", stage,
                                  {.format = RHIResourceFormat::D32SignedFloat,
                                   .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
                g->BindBufferStorageRead(p, res.probeVolumeBuffer, stage, "volumes");
                g->BindTextureSampler(p, probeSampler, "probeSampler");
                g->BindBufferStorageRead(p, res.probeSpatial, stage, "spatial");
                g->BindDescriptorSetRead(p, "gTextures3D", res.textures3D->GetDescriptorSetLayout());
                g->BindBufferUniform(p, out.globalUBO, RHIPipelineStageBits::VertexShader | stage, "globalParams");
                g->BindPushConstant(p, RHIShaderStageBits::Vertex | RHIShaderStageBits::Fragment, 0, sizeof(ProbeGizmoPush));
                g->BindVertexInput(
                    p,
                    {.bindings = {{{sizeof(ProbeMarker), true}}},
                     .attributes = {
                         {{.location = 0,
                           .offset = offsetof(ProbeMarker, position),
                           .format = RHIResourceFormat::R32G32B32SignedFloat},
                          {.location = 1, .offset = offsetof(ProbeMarker, index), .format = RHIResourceFormat::R32Uint},
                          {.location = 2,
                           .offset = offsetof(ProbeMarker, metric),
                           .format = RHIResourceFormat::R32SignedFloat}}}});
                g->PassSetRasterizerFlags(p, {.cullMode = RHIPipelineState::PipelineStateDesc::Rasterizer::CullNone},
                                          {.depthTest = false, .depthWrite = false});
            },
            [this, pool = res.textures3D](PassHandle p, Renderer* g, RHICommandList* cmd)
            {
                if (probeMarkers.empty())
                    return;
                g->CmdSetPipeline(p, cmd);
                g->CmdBindDescriptorSet(p, cmd, "gTextures3D", pool->GetDescriptorSet());
                g->CmdSetPushConstant(p, cmd, RHIShaderStageBits::Vertex | RHIShaderStageBits::Fragment, 0,
                                      ProbeGizmoPush{float2(displayExtent.x, displayExtent.y), probeRadius,
                                                     probeSphereExposure});
                DrawGizmoInstances(p, g, cmd, probeMarkers, probeUploads);
            });
    }

    namespace
    {
        void HeatLegend(ImVec2 origin, ImVec2 size, int mode, uint32_t paths, float targetRSE)
        {
            if (size.x < UI::Pixels(260) || size.y < UI::Pixels(140))
                return;
            auto* draw = ImGui::GetWindowDrawList();
            float x = origin.x + UI::Pixels(15), h = ImGui::GetTextLineHeightWithSpacing();
            float y = origin.y + size.y - 3 * h - UI::Pixels(15), w = UI::Pixels(222);
            draw->AddRectFilled({x - 7, y - 6}, {x + w + 7, y + 3 * h + 4}, IM_COL32(11, 14, 18, 221), 5);
            draw->AddText({x, y}, IM_COL32_WHITE, probeViewNames[mode]);
            ImU32 colors[] = {IM_COL32(26, 74, 242, 255), IM_COL32(13, 209, 194, 255), IM_COL32(255, 209, 43, 255),
                              IM_COL32(250, 38, 18, 255)};
            for (int i = 0; i < 3; ++i)
                draw->AddRectFilledMultiColor({x + i * w / 3, y + 1.14f * h}, {x + (i + 1) * w / 3, y + 1.68f * h},
                                              colors[i], colors[i + 1], colors[i + 1], colors[i]);
            auto high = mode == ProbeSamples ? Format("{}", paths)
                      : mode == ProbePilotRSE ? Format("{:.3g}%+", 200 * targetRSE)
                      : String(mode == ProbeSurfaceSamples || mode == ProbeSurfaceHits ? "4095+ (log)"
                               : mode == ProbeCacheReuse ? "100%" : "100%+");
            if (mode == ProbePilotRSE)
            {
                auto label = Format("Target {:.3g}%", 100 * targetRSE);
                draw->AddText({x + w - ImGui::CalcTextSize(label.c_str()).x, y}, IM_COL32_WHITE, label.c_str());
                draw->AddLine({x + w * .5f, y + 1.1f * h}, {x + w * .5f, y + 1.75f * h}, IM_COL32_WHITE);
            }
            draw->AddText({x, y + 2 * h}, IM_COL32_WHITE, "0");
            draw->AddText({x + w - ImGui::CalcTextSize(high.c_str()).x, y + 2 * h}, IM_COL32_WHITE, high.c_str());
            draw->AddText({x + UI::Pixels(25), y + 2 * h}, IM_COL32(187, 191, 196, 255), "Gray = no data");
        }

        void DrawOccupancy(CameraView& view, FProbeVolume const& field, int level, float opacity, float distance)
        {
            if (opacity <= 0) return;
            const auto& grid = field.grid;
            const auto step = grid.Step();
            const auto inv = inverse(grid.axes);
            const float3 eye(view.ubo.camPosition);
            const float3 localEye = (inv * eye - grid.lower) / step;
            const auto& camera = view.ubo.view;
            const bool ortho = view.ubo.cameraProjection == uint32_t(CameraProjection::Orthographic);
            const float3 back(camera[0].z, camera[1].z, camera[2].z);
            const float3 localBack = inv * back;
            const float3 reach = distance / (grid.FaceDistances() * step);
            const int alpha = int(opacity * 255 + .5f);
            view.blockPush = {float4(grid.axes[0] * (.5f * step.x), 0),
                              float4(grid.axes[1] * (.5f * step.y), 0),
                              float4(grid.axes[2] * (.5f * step.z), 0),
                              float2(view.displayExtent.x, view.displayExtent.y)};

            auto block = [&](float3 origin, float scale, ImU32 color)
            {
                float3 center = origin + .5f * scale;
                float3 delta = localEye - center;
                if (any(greaterThan(abs(delta), reach + .5f * scale))) return;
                const float3 closest = clamp(delta, float3(-.5f * scale), float3(.5f * scale));
                float3 d = grid.axes * ((delta - closest) * step);
                if (dot(d, d) > distance * distance) return;
                // Blend once per box. When inside a box its exit faces are visible.
                float3 toward = ortho ? localBack : delta;
                float plane = ortho ? 0.f : .5f * scale;
                uint32_t faces = 0;
                for (int a = 0; a < 3; ++a)
                    if (abs(toward[a]) > plane)
                        faces |= 1u << (2 * a + (toward[a] > 0));
                view.probeBlocks.push_back({grid.axes * (grid.lower + center * step), scale, color,
                                            faces ? faces : 63u});
            };
            if (level == 0)
            {
                // A tile can straddle the lower grid bound. Subtract the phase
                // in signed space and show its entire allocated footprint.
                auto phase = field.sparse->phase;
                for (auto const& tile : field.sparse->tileCells)
                {
                    uint32_t cells = 0, first = ~0u;
                    for (auto id : tile)
                        if (id != ~0u)
                        {
                            ++cells;
                            first = id;
                        }
                    if (!cells) continue;
                    uint3 start = (field.BaseCellPosition(first) + phase) / 3u * 3u;
                    block(float3(start) - float3(phase), 3.f, IM_COL32(35, 72 + 160 * cells / 27, 255, alpha));
                }
            }
            else if (!field.bricks.empty())
            {
                // Keep parent blocks faint when viewing their children through them.
                const int parentAlpha = level == 3 ? int(.4f * alpha + .5f) : alpha;
                for (uint32_t i = 0; i < field.cells.size(); ++i)
                {
                    uint32_t parent = field.cells[i];
                    if (parent == ~0u) continue;
                    float3 p(field.BaseCellPosition(i));
                    if (level != 2)
                        block(p, 1.f, IM_COL32(255, 141, 35, parentAlpha));
                    if (level == 1 || field.children.empty()) continue;
                    for (uint32_t j = 0; j < 27; ++j)
                        if (field.children[27 * parent + j] != ~0u)
                            block(p + float3(j % 3, j / 3 % 3, j / 9) / 3.f, 1.f / 3, IM_COL32(46, 243, 128, alpha));
                }
            }
            auto depth = [&](float3 p) { return ortho ? dot(eye - p, back) : dot(p - eye, p - eye); };
            std::sort(view.probeBlocks.begin(), view.probeBlocks.end(),
                      [&](auto& a, auto& b) { return depth(a.center) > depth(b.center); });
        }

        // Each lattice edge is a single wire, even across the shared faces of adjacent bricks.
        void DrawField(CameraView& view, FProbeVolume const& field, FProbeDebug const* debug, bool spheres, bool bricks, float distance)
        {
            auto& grid = field.grid;
            const uint3 n = grid.counts, cells = n - 1u;
            const float3 step = grid.Step();
            const float3 first = grid.lower;
            const float3 eye(view.ubo.camPosition);
            const float3 gridEye = inverse(grid.axes) * eye;
            const float3 gridRadius = distance / grid.FaceDistances();
            const float limit = distance * distance;
            const auto vp = view.ubo.proj * view.ubo.view;
            const bool matrix = IsMatrixProjection(view.ubo.cameraProjection);
            const auto base = field.BaseCount();
            Vector<uint8_t> seen(GLOBAL_ALLOC);
            if (spheres)
                seen.resize(field.probes.size() - base);
            auto marker = [&](uint32_t id, float3 origin)
            {
                bool valid = field.ProbeValid(id);
                float3 offset = debug && id < debug->relocations.size() ? debug->relocations[id] : float3(0);
                origin = grid.axes * origin;
                float3 p = origin + offset;
                if (dot(p - eye, p - eye) > limit)
                    return;
                if (matrix)
                {
                    auto q = vp * float4(p, 1);
                    if (q.w <= 0 || q.z < 0 || q.z > q.w || abs(q.x) > 1.1f * q.w || abs(q.y) > 1.1f * q.w)
                        return;
                }
                if (offset != float3(0))
                {
                    view.lightGizmos.push_back({origin, p, IM_COL32(255, 205, 45, 255), {}});
                    id |= 0x80000000u; // Gold rim even when the sphere covers the relocation line.
                }
                view.probeMarkers.push_back({p, valid ? id : ~0u});
            };
            auto line = [&](float3 p, int axis, ImU32 color, float scale = 1.f)
            {
                auto end = p;
                end[axis] += step[axis] * scale;
                p = grid.axes * p;
                end = grid.axes * end;
                auto segment = end - p;
                float3 d = p + segment * clamp(dot(eye - p, segment) / dot(segment, segment), 0.f, 1.f) - eye;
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
                auto i = field.BaseCellAt(c);
                return field.cells.empty() || i == ~0u ? ~0u : field.cells[i];
            };
            // Include the preceding cell and the baker's relocation margin along each axis.
            auto bound = [&](float3 d)
            {
                return uint3(clamp(floor((gridEye + d - first) / step), float3(0), float3(cells)));
            };
            uint3 lo = bound(-gridRadius);
            lo -= min(lo, uint3(1));
            uint3 hi = min(bound(gridRadius) + 2u, cells);
            for (uint32_t id = 0; id < base; ++id)
            {
                uint3 c = field.sparse->vertices[id];
                if (any(lessThan(c, lo)) || any(greaterThan(c, hi))) continue;
                float3 p = first + float3(c) * step;
                if (spheres)
                    marker(id, p);
                if (bricks)
                {
                    // Only draw edges belonging to at least one occupied cell.
                    uint32_t edges = 0;
                    for (uint32_t k = 0; k < 8 && edges != 7; ++k)
                    {
                        uint3 cell = c - uint3(k & 1, (k >> 1) & 1, k >> 2);
                        if (field.BaseCellAt(cell) != ~0u) edges |= 7u ^ k;
                    }
                    for (int a = 0; a < 3; ++a)
                        if (edges & (1u << a))
                            line(p, a, IM_COL32(62, 159, 255, 180));
                }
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
        view.probeBlocks.clear();
        if (view.bakeMode == BakeMode::Unlit)
            return false;
        for (auto const& c : scene->components)
        {
            if (c.type != "ReflectionProbe")
                continue;
            auto owner = std::ranges::find(scene->nodes, c.owner, &Node::documentID);
            if (owner == scene->nodes.end() || !owner->visible)
                continue;
            bool selected = selection.ContainsNode(int(owner - scene->nodes.begin()));
            if (!selected && !showProbeBounds)
                continue;
            auto pivot = owner->OriginWorld();
            auto world = c.reflection.BoxWorld(pivot);
            auto color = selected ? IM_COL32(255, 202, 82, 240) : IM_COL32(211, 168, 84, 128);
            FProbeGrid{float3(-1), float3(1)}.ForEachEdge([&](float3 a, float3 b)
            {
                view.lightGizmos.push_back({float3(world * float4(a, 1)), float3(world * float4(b, 1)), color, {}});
            });
            auto p = c.reflection.Origin(pivot);
            for (int axis = 0; axis < 3; ++axis)
            {
                float3 d(0);
                d[axis] = .1f;
                view.lightGizmos.push_back({p - d, p + d, color, {}});
            }
        }
        if (view.bakeMode != BakeMode::APV)
            return false;

        auto& region = SelectedProbe();
        auto& activeProbes = publishedProbes;
        auto debug = FindProbeDebug(activeProbes);
        int mode = view.config.probeDebug;
        int color = debug && showProbeSpheres ? probeColor : 0;
        if (color && ProbeMetricUnavailable(color, debug.get()))
            color = 0;
        if (debug && mode >= 7 && view.display == Display::Rendered && view.pipeline == Pipeline::Raster)
            HeatLegend(origin, size, mode, activeProbes->paths, debug->targetCacheRSE);
        else if (color)
            HeatLegend(origin, size, color, activeProbes->paths, debug->targetCacheRSE);
        if (activeProbes && showProbeOccupancy)
            DrawOccupancy(view, *activeProbes, probeBlockLevel, probeBlockOpacity, probeDistance);
        if (activeProbes && (showProbeSpheres || showProbeBricks))
        {
            view.probeSphereExposure = std::exp2(probeSphereEV);
            view.probeRadius = UI::Pixels(probeRadius) * view.displayExtent.y / size.y;
            DrawField(view, *activeProbes, debug.get(), showProbeSpheres, showProbeBricks, probeDistance);
            if (debug && showProbeSpheres)
            {
                auto vp = view.ubo.proj * view.ubo.view;
                float2 half{.5f * size.x, -.5f * size.y};
                auto mouse = ImGui::GetMousePos();
                float2 cursor{mouse.x - origin.x - half.x, mouse.y - origin.y + half.y};
                uint32_t hot = ~0u;
                for (auto& marker : view.probeMarkers)
                {
                    if (marker.index == ~0u)
                        continue;
                    uint32_t id = marker.index & 0x7fffffffu;
                    if (color)
                        marker.metric = ProbeHeatValue(color, *debug, id, activeProbes->paths);
                    if (!hovered || !IsMatrixProjection(view.ubo.displayProjection))
                        continue;
                    auto q = vp * float4(marker.position, 1);
                    auto delta = (float2(q) / q.w - view.ubo.rasterJitterNDC) * half - cursor;
                    if (length(delta) <= UI::Pixels(probeRadius))
                        hot = id;
                }
                if (hot != ~0u)
                {
                    auto& d = debug->probes[hot];
                    ImGui::BeginTooltip();
                    ImGui::Text("Probe %u    %u paths", hot, d.samples);
                    auto percent = [](const char* label, float value)
                    {
                        if (value >= 0)
                            ImGui::Text("%s    %.2f%%", label, value * 100);
                        else
                            ImGui::TextDisabled("%s    No estimate", label);
                    };
                    percent("Gather uncertainty", d.gatherError);
                    if (debug->invCellSize)
                    {
                        percent("Cache reuse", d.reuse);
                        percent("Mean cache uncertainty", d.cacheError);
                        if (hot < debug->probeRSE.size())
                            percent("Pilot probe RSE", debug->probeRSE[hot]);
                    }
                    ImGui::EndTooltip();
                }
            }
        }

        bool bounds = showProbeBounds || (region.node >= 0 && selection.ContainsNode(region.node));
        if (bounds && region.grid.lower == float3(0) && region.grid.upper == float3(0))
            FitProbeGrid();
        auto grid = scene->ProbeWorldGrid(region);
        auto& drag = probeDrag;
        auto& io = ImGui::GetIO();
        const auto id = ImGui::GetID("##probeFace");
        const bool editable = bounds && scene->ProbeVisible(region) && IsMatrixProjection(view.ubo.displayProjection) &&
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

        auto drawBounds = [&](FProbeGrid const& box, ImU32 color)
        {
            box.ForEachEdge([&](float3 p, float3 q) { view.lightGizmos.push_back({p, q, color, {}}); });
        };
        for (auto& other : scene->probeRegions)
        {
            if (!showProbeBounds || &other == &region || !scene->ProbeVisible(other))
                continue;
            drawBounds(scene->ProbeWorldGrid(other), IM_COL32(128, 188, 226, 105));
        }
        if (!scene->ProbeVisible(region) || !grid.ValidAxes() || any(lessThanEqual(grid.upper, grid.lower)))
            return captured;
        drawBounds(grid, IM_COL32(80, 248, 200, 240));
        if (!editable)
            return captured;
        auto* draw = ImGui::GetWindowDrawList();
        auto vp = view.ubo.proj * view.ubo.view * mat4(grid.axes);
        float2 halfSize{.5f * size.x, -.5f * size.y};
        for (int axis = 0; axis < 3; ++axis)
        {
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
