#define SDL_MAIN_HANDLED
#define FOUNDATION_EXAMPLES_IMPLEMENTATION
#include <RenderCore/ImmediateContext.hpp>
#include <imgui.h>
#include "Example.hpp"

namespace ProbeExample
{
    // The base atlas and both refinement levels use 4^3 probes per tile.
    // Record the nominal boundaries, independent of gather-point relocation.
    static Vector<float4> BrickVertices(FProbeVolume const& field, Array<BrickOverlay::Level, 3>& levels)
    {
        using Edge = Array<uint32_t, 4>; // Integer origin and axis, in thirds of a base cell.
        Vector<Edge> edges(GLOBAL_ALLOC);
        Vector<float4> vertices(GLOBAL_ALLOC);
        auto const& grid = field.grid;
        const uint3 cells = grid.counts - 1u;
        const uint3 limit = cells * 3u;
        auto const step = grid.Step() / 3.f;
        auto vertex = [&](uint3 p)
        { vertices.emplace_back(grid.axes * (grid.lower + float3(p) * step), float(p.z) / limit.z); };
        auto coord = [](uint32_t i, uint3 n) { return uint3(i % n.x, i / n.x % n.y, i / (n.x * n.y)); };
        for (uint32_t level = 0, side = 9; level < 3; ++level, side /= 3)
        {
            auto& range = levels[level];
            range = {.first = uint32_t(vertices.size())};
            edges.clear();
            uint3 offset = level == 0 ? field.sparse->phase * 3u : uint3(0);
            auto box = [&](uint3 origin)
            {
                ++range.bricks;
                for (uint32_t axis = 0; axis < 3; ++axis)
                    for (uint32_t i = 0; i < 4; ++i)
                    {
                        auto p = origin;
                        if (i & 1)
                            p[(axis + 1) % 3] += side;
                        if (i & 2)
                            p[(axis + 2) % 3] += side;
                        p = clamp(p, offset, limit + offset);
                        edges.push_back({p.x, p.y, p.z, axis});
                    }
            };
            if (level == 0)
            {
                for (auto const& tile : field.sparse->tileCells)
                {
                    auto i = std::find_if(tile.begin(), tile.end(), [](uint32_t id) { return id != ~0u; });
                    box((field.BaseCellPosition(*i) + field.sparse->phase) / 3u * side);
                }
            }
            else if (level == 1 || !field.children.empty())
            {
                for (uint32_t i = 0; i < field.cells.size(); ++i)
                {
                    uint32_t parent = field.cells[i];
                    if (parent == ~0u)
                        continue;
                    uint3 origin = field.BaseCellPosition(i) * 3u;
                    if (level == 1)
                        box(origin);
                    else
                        for (uint32_t j = 0; j < 27; ++j)
                            if (field.children[27 * parent + j] != ~0u)
                                box(origin + coord(j, uint3(3)));
                }
            }
            // Shared edges must not get brighter with every adjacent brick.
            std::sort(edges.begin(), edges.end());
            edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
            for (auto [x, y, z, axis] : edges)
            {
                uint3 p{x, y, z};
                vertex(p - offset);
                p[axis] = (p[axis] / side + 1) * side;
                vertex(min(p - offset, limit));
            }
            range.vertices = uint32_t(vertices.size()) - range.first;
        }
        return vertices;
    }

    void CheckBrickLayout()
    {
        FProbeVolume field;
        field.grid = {{1, 2, 3}, {13, 8, 12}, {5, 2, 2}, mat3({0, 0, -1}, {0, 1, 0}, {1, 0, 0})};
        CHECK(field.SetFullCoverage());
        Array<BrickOverlay::Level, 3> levels;
        auto v = BrickVertices(field, levels);
        // Two adjacent tiles share four edges. The partial tile must end on the volume face.
        CHECK(levels[0].bricks == 2 && v.size() == 40);
        for (float4 p : v)
        {
            auto q = transpose(field.grid.axes) * float3(p);
            CHECK(all(greaterThanEqual(q, field.grid.lower)) && all(lessThanEqual(q, field.grid.upper)));
        }
        field.cells.assign(4, ~0u);
        field.cells[1] = 1;
        field.cells[2] = 0;
        v = BrickVertices(field, levels);
        CHECK(levels[1].bricks == 2 && levels[1].vertices == 40 && levels[2].bricks == 0);
        field.children.assign(54, ~0u);
        field.children[27 + 2 + 3 + 18] = 2;
        v = BrickVertices(field, levels);
        CHECK(levels[2].bricks == 1 && levels[2].vertices == 24);
        CHECK(v[levels[2].first] == float4(9, 4, -6, 2.f / 3));
        CHECK(v.back() == float4(12, 6, -7, 1));
        std::fprintf(stderr, "Probe brick outline checks passed\n");
    }

    void BrickOverlay::Upload(RHIDevice* device, FProbeVolume const& field)
    {
        auto vertices = BrickVertices(field, levels);
        size_t bytes = vertices.size() * sizeof(float4);
        buffer = ImmediateCreateBuffer(
            device,
            {.usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::TransferDestination, .size = bytes},
            vertices.data(), bytes);
        std::fprintf(stderr, "Brick outlines: %u base tiles, %u L1, %u L2, %zu edges\n", levels[0].bricks,
                     levels[1].bricks, levels[2].bricks, vertices.size() / 2);
    }

    constexpr float4 colors[] = {{1, .8f, .28f, .5f}, {.16f, .64f, 1, .65f}, {.26f, 1, .54f, .78f}};

    void BrickOverlay::Controls(ExampleInputState& input)
    {
        input.wantResizeOrRebuild |= ImGui::Checkbox("Brick outlines  [B]", &visible);
        if (!visible || !buffer)
            return;
        constexpr const char* names[] = {"Base", "L1", "L2"};
        for (int i = 0; i < 3; ++i)
        {
            if (!levels[i].bricks)
                continue;
            if (i)
                ImGui::SameLine();
            const auto c = colors[i];
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(c.x, c.y, c.z, 1));
            ImGui::CheckboxFlags(Format("{} {}", names[i], levels[i].bricks).c_str(), &mask, 1u << i);
            ImGui::PopStyleColor();
        }
        ImGui::SliderFloat("Z cut", &cut, 0, 1, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("Clip outlines along the grid's positive Z axis.");
    }

    void BrickOverlay::AddPass(Renderer* r, RendererOutputs const& out, ResourceHandle image) const
    {
        auto lines = r->CreateResource("Brick edges", buffer.Get());
        auto size = image == kInvalidHandle ? r->GetSwapchainExtent() : out.extent;
        constexpr auto stages = RHIShaderStageBits::Vertex | RHIShaderStageBits::Fragment;
        struct Push
        {
            float4 color;
            float2 depthScale;
            float cut;
            uint32_t first;
        };
        r->CreatePass(
            "Brick outlines", RHIDeviceQueueType::Graphics, 0,
            [=](PassHandle p, Renderer* g)
            {
                auto shader = g->GetApplication()->ResolveRelativePathBase("Data/Shaders/ProbeBricks.spv");
                g->BindShader(p, RHIShaderStageBits::Vertex, "vertMain", shader);
                g->BindShader(p, RHIShaderStageBits::Fragment, "fragMain", shader);
                g->BindBufferUniform(p, out.globalUBO,
                                     RHIPipelineStageBits::VertexShader | RHIPipelineStageBits::FragmentShader,
                                     "globalParams");
                g->BindBufferStorageRead(p, lines, RHIPipelineStageBits::VertexShader, "vertices");
                g->BindTextureSRV(p, out.depth, "sceneDepth", RHIPipelineStageBits::FragmentShader,
                                  {.format = RHIResourceFormat::D32SignedFloat,
                                   .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Depth)});
                g->BindPushConstant(p, stages, 0, sizeof(Push));
                using State = RHIPipelineState::PipelineStateDesc;
                auto blend = State::Attachment::Blending::GetAlphaBlending();
                if (image == kInvalidHandle)
                    g->BindBackbufferRTV(p, blend);
                else
                    g->BindTextureRTV(
                        p, image,
                        {.format = RHIResourceFormat::R8G8B8A8Unorm, .range = RHITextureSubresourceRange::Create()},
                        blend);
                g->PassSetRasterizerFlags(p, {.cullMode = State::Rasterizer::CullNone},
                                          {.depthTest = false, .depthWrite = false});
            },
            [=, this](PassHandle p, Renderer* g, RHICommandList* cmd)
            {
                g->CmdSetPipeline(p, cmd);
                g->CmdBeginGraphics(p, cmd, size, {{{RHIAttachmentLoadOp::Load}}});
                cmd->SetViewport(0, 0, size.x, size.y, 0, 1, true).SetScissor(0, 0, size.x, size.y);
                for (int i = 0; i < 3; ++i)
                {
                    if (!(mask & (1u << i)) || !levels[i].vertices)
                        continue;
                    Push pc{
                        colors[i], {float(out.extent.x) / size.x, float(out.extent.y) / size.y}, cut, levels[i].first};
                    g->CmdSetPushConstant(p, cmd, stages, 0, pc);
                    cmd->Draw(6, levels[i].vertices / 2);
                }
                cmd->EndGraphics();
            });
    }
} // namespace ProbeExample
