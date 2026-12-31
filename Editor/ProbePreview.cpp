#include <Renderer/Rasterizer/ProbeLighting.hpp>
#include <utility>
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    void ProbeExposureSlider(const char* label, float& ev, const char* help)
    {
        // A preview slider and its view selector can have the same label in the APV popup.
        ImGui::PushID(&ev);
        ImGui::SliderFloat(label, &ev, -12.f, 12.f, "%+.2f EV", ImGuiSliderFlags_AlwaysClamp);
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
            ev = 0;
        ImGui::SetItemTooltip("%s\nCtrl-click to enter a value. Right-click to reset to 0 EV.", help);
        ImGui::PopID();
    }

    void ProbePreview::Target::Reset()
    {
        if (!graph)
            return;
        ImGui_ImplFoundation_RemoveImage(image);
        image = 0;
        // Scene teardown and bindless pool growth both drain the old submissions first.
        graph->ReleaseAfterGPUCompletion();
        graph.reset();
    }

    void ProbePreview::Reset()
    {
        capture.Reset();
        volume.Reset();
        selectedField = {};
    }

    void ProbePreview::Target::Render(Workspace& w, bool field, ProbePreviewPush const& next, uint64_t hash)
    {
        auto* scene = w.scene->gpu.get();
        auto* pool = field ? scene->GetTexture3DPool() : scene->GetTextureCubePool();
        auto size = pool->GetStats().capacity;
        if (capacity != size)
            Reset();
        if (graph && hash == revision && next == params)
            return;
        revision = hash;
        params = next;
        if (!graph)
        {
            capacity = size;
            RendererDesc desc{.asyncCompute = false, .threadCount = 0, .sharedPipelineCache = w.pipelineCache.get()};
            graph = ConstructUnique<Renderer>(GLOBAL_ALLOC, desc, w.device, RHIDeviceHandle<RHISwapchain>{},
                                              w.jobs.get(), GLOBAL_ALLOC);
            graph->BeginSetup();
            constexpr auto format = RHIResourceFormat::R8G8B8A8Unorm;
            auto range = RHITextureSubresourceRange::Create();
            const uint32_t height = kCrossHeight + (field ? kPreviewSide : 0);
            auto result = graph->CreatePersistentResource(
                "Inspector preview",
                RHITextureDesc{.usage = RHITextureUsageBits::StorageImage | RHITextureUsageBits::SampledImage,
                               .extent = {kPreviewSide, height, 1},
                               .format = format});
            using Address = RHIDeviceSampler::SamplerDesc::AddressMode;
            auto sampler = graph->CreateSampler({.addressMode = {.u = Address::ClampToEdge,
                                                                 .v = Address::ClampToEdge,
                                                                 .w = Address::ClampToEdge}});
            RendererResources gpu{.scene = scene, .textures3D = scene->GetTexture3DPool()};
            if (field)
            {
                gpu.probeVolumeBuffer = graph->ImportResource("Probe volumes", scene->GetProbeVolumeBuffer());
                gpu.probeSpatial = graph->ImportResource("Probe spatial data", scene->GetProbeSpatialBuffer());
            }
            graph->CreatePass(
                field ? "Preview irradiance" : "Preview capture", RHIDeviceQueueType::Graphics, 0,
                [=](PassHandle p, Renderer* r)
                {
                    auto path = field ? "Data/Shaders/EditorProbePreview.spv" : "Data/Shaders/EditorCapturePreview.spv";
                    uint32_t options = 0;
                    r->BindShader(p, RHIShaderStageBits::Compute, "main",
                                  r->GetApplication()->ResolveRelativePathBase(path),
                                  field ? AsBytes(AsSpan(options)) : Span<const char>{});
                    r->BindPushConstant(p, RHIShaderStageBits::Compute, 0, sizeof(ProbePreviewPush));
                    if (field)
                        BindProbeField(r, p, gpu, sampler, false);
                    else
                    {
                        r->BindDescriptorSetRead(p, "gTexturesCube", pool->GetDescriptorSetLayout());
                        r->BindTextureSampler(p, sampler, "cubeSampler");
                    }
                    r->BindTextureUAV(p, result, "preview", RHIPipelineStageBits::ComputeShader,
                                      {.format = format, .range = range});
                },
                [=, this](PassHandle p, Renderer* r, RHICommandList* cmd)
                {
                    if (field)
                        CmdSetProbePipeline(r, p, cmd, gpu);
                    else
                    {
                        r->CmdSetPipeline(p, cmd);
                        r->CmdBindDescriptorSet(p, cmd, "gTexturesCube", pool->GetDescriptorSet());
                    }
                    r->CmdSetPushConstant(p, cmd, RHIShaderStageBits::Compute, 0, params);
                    uint32_t rows = field && params.mode != kIrradianceSlice ? kPreviewSide : height;
                    r->CmdDispatch(p, cmd, {kPreviewSide, rows, 1});
                });
            graph->CreatePass(
                "Expose preview to ImGui", RHIDeviceQueueType::Graphics, 0,
                [=](PassHandle p, Renderer* r)
                {
                    r->MakePassUncullable(p);
                    r->BindTextureShaderRead(p, result, RHIPipelineStageBits::FragmentShader, range);
                },
                FRecordDefault{});
            graph->EndSetup();
            auto view =
                graph->DerefResource(result).Get<RHITexture*>()->CreateTextureView({.format = format, .range = range});
            image = ImGui_ImplFoundation_AddImage(
                view.Get(), field ? ImGuiImplFoundationImageSamplerNearest : ImGuiImplFoundationImageSamplerLinear);
        }
        graph->BeginExecute();
        SubmitEditorGraph(*graph);
    }

    namespace
    {
        constexpr auto clampSlider = ImGuiSliderFlags_AlwaysClamp;
        constexpr float sliceEnd = float(kPreviewSide) / (kPreviewSide + kCrossHeight);

        void Exposure(float& ev)
        {
            if (ImGui::GetContentRegionAvail().x < UI::Pixels(140))
                ImGui::SetNextItemWidth(-1);
            else
                UI::Property("Exposure");
            ProbeExposureSlider("##exposure", ev, "Preview exposure only.");
        }

        void Cross(ImTextureID image, float width, bool field)
        {
            ImGui::Image(image, {width, width * .75f}, {0, field ? sliceEnd : 0.f});
            if (!ImGui::IsItemVisible())
                return;
            auto origin = ImGui::GetItemRectMin();
            auto* draw = ImGui::GetWindowDrawList();
            const char* names[] = {"+Y", "-X", "+Z", "+X", "-Z", "-Y"};
            for (int i = 0; i < 6; ++i)
            {
                auto x = i == 0 || i == 5 ? 1 : i - 1;
                auto y = i == 0 ? 0 : i == 5 ? 2 : 1;
                ImVec2 p{origin.x + width * .25f * x, origin.y + width * .25f * y};
                auto size = ImGui::CalcTextSize(names[i]);
                if (width * .25f < size.x + 4)
                    break;
                draw->AddRectFilled(p, {p.x + size.x + 4, p.y + size.y}, IM_COL32(0, 0, 0, 165));
                draw->AddText({p.x + 2, p.y}, IM_COL32_WHITE, names[i]);
            }
        }
    } // namespace

    void ProbePreview::DrawCapture(Workspace& w, ScriptComponent const* reflection)
    {
        if (!ImGui::TreeNode(reflection ? "Capture preview" : "Prefiltered sky preview"))
            return;
        auto& scene = *w.scene;
        const char* status = nullptr;
        TextureHandle texture = w.environmentHandles.specular;
        float exposure = reflection ? 1.f : scene.environmentRadianceScale;
        if (reflection)
        {
            auto const& probe = reflection->reflection;
            auto owner = std::ranges::find(scene.nodes, reflection->owner, &Node::documentID);
            if (w.reflectionBakeTarget && reflection->documentID == w.reflectionBakeTarget)
                status = "Baking reflection...";
            else if (!probe.capture)
                status = "No baked capture.";
            else if (owner == scene.nodes.end() || !owner->visible)
                status = "Reflection probe hidden.";
            else if (!probe.MatchesOrigin(owner->OriginWorld()))
                status = "Capture out of date.";
            texture = scene.ReflectionTexture(probe);
        }
        if (!reflection)
            w.environmentPreview = true;
        if (!status && (!texture.IsValid() || scene.gpu->Query(texture) != GPUScene::Result::Ready))
            status = "Waiting for the published texture.";
        if (status)
            ImGui::TextDisabled("%s", status);
        else
        {
            auto const& desc = scene.gpu->GetTextureCubePool()->GetResource(texture.index)->mDesc;
            int last = int(desc.mipLevels) - 1;
            mip = std::clamp(mip, 0, last);
            UI::Property("GGX mip");
            ImGui::SliderInt("##mip", &mip, 0, last, "%d", clampSlider);
            ImGui::SetItemTooltip("Mip 0 is the sharp cubemap. Higher levels show the GGX filter.");
            Exposure(captureEV);
            ImGui::TextDisabled("%u x %u x 6   %s", std::max(1u, desc.extent.x >> mip),
                                std::max(1u, desc.extent.y >> mip),
                                desc.format == RHIResourceFormat::E5B9G9R9Ufloat ? "RGB9E5" : "RGBA16F");
            float width = std::max(1.f, ImGui::GetContentRegionAvail().x);
            if (ImGui::IsRectVisible({width, width * .75f}))
            {
                capture.Render(w, false,
                               {.source = texture.index, .index = uint32_t(mip), .exposure = exposure * std::exp2(captureEV)},
                               texture.version);
                Cross(capture.image, width, false);
                ImGui::SetItemTooltip("Stored radiance before lighting adjustments and box projection.");
            }
            else
                ImGui::Dummy({width, width * .75f});
        }
        ImGui::TreePop();
    }

    namespace
    {
        bool AxisButtons(int& selected, bool normal)
        {
            constexpr const char* directions[] = {"+X", "-X", "+Y", "-Y", "+Z", "-Z"};
            constexpr const char* axes[] = {"X", "Y", "Z"};
            const int count = normal ? IM_ARRAYSIZE(directions) : IM_ARRAYSIZE(axes);
            ImGui::PushID(normal ? "Normal" : "Slice axis");
            const bool compact = normal && ImGui::GetContentRegionAvail().x < UI::Pixels(110);
            const float height = ImGui::GetFrameHeight();
            if (compact)
                ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * .85f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {0, (height - ImGui::GetFontSize()) * .5f});
            UI::ButtonRow buttons(count);
            int next = selected;
            for (int i = 0; i < count; ++i)
            {
                const char* label = normal ? directions[i] : axes[i];
                ImU32 color = UI::AxisColors[normal ? i / 2 : i];
                if (i == selected)
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_ChildBg));
                    ImGui::PushStyleColor(ImGuiCol_Button, color);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, color);
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, color);
                }
                else
                    ImGui::PushStyleColor(ImGuiCol_Text, color);
                if (buttons.Button(label))
                    next = i;
                ImGui::PopStyleColor(i == selected ? 4 : 1);
                if (normal)
                    ImGui::SetItemTooltip("Normal %s in world space\nResolved E / pi before albedo.", label);
                else
                    ImGui::SetItemTooltip("Slice axis %s", label);
            }
            ImGui::PopStyleVar();
            if (compact)
                ImGui::PopFont();
            ImGui::PopID();
            return std::exchange(selected, next) != next;
        }

        uint32_t Linear(uint3 p, uint3 n) { return p.x + n.x * (p.y + n.y * p.z); }

        // Tiles are contiguous in X-major order. Their coordinates can wrap on X and Y.
        struct AtlasSlices
        {
            uint32_t last, period;

            AtlasSlices(GPUScene::ProbeAtlasInfo const& info, uint32_t count, int axis)
            {
                uint3 tiles = info.extent / 4u;
                uint32_t stride = axis == 0 ? 1u : axis == 1 ? tiles.x : tiles.x * tiles.y;
                last = (count - 1) / stride;
                period = tiles[axis];
            }
            int Middle() const { return int(4 * ((last / 2) % period) + 1); }
            bool Contains(uint32_t slice) const
            {
                return slice / 4 <= last;
            }
        };

        uint32_t BaseProbeAt(FProbeVolume const& field, uint3 p)
        {
            for (uint32_t k = 0; k < 8; ++k)
            {
                uint3 corner(k & 1, (k >> 1) & 1, k >> 2);
                auto cell = field.BaseCellAt(p - corner);
                if (cell != ~0u) return field.BaseCorner(cell, corner);
            }
            return ~0u;
        }

        void VisibilityTooltip(FProbeVolume const& field, ProbePreviewPush const& pc, uint3 p)
        {
            uint3 cell = p / pc.octants;
            uint32_t i = pc.cellBase ? pc.cellBase + Linear(cell, pc.shape / pc.octants) : field.BaseCellAt(cell);
            if (i == ~0u) return;
            uint32_t octant = Linear(p % pc.octants, uint3(pc.octants));
            uint32_t mask =
                pc.octants == 2 ? field.cellVisibility[i][octant] : (field.cellValidity[i / 4] >> (8 * (i % 4))) & 255u;
            if (!ImGui::BeginTooltip())
                return;
            ImGui::Text("Cell (%u, %u, %u)", cell.x, cell.y, cell.z);
            if (pc.octants == 2)
                ImGui::Text("Octant %u", octant);
            ImGui::Text("0x%02X    %s   (bits 7 to 0)", mask,
                        Bitset<8>(mask).to_string<char, std::char_traits<char>, StlDefaultAllocator<char>>().c_str());
            ImGui::TextUnformatted("Corner bit = x + 2y + 4z");
            ImGui::EndTooltip();
        }

        void AtlasTooltip(FProbeVolume const& field, GPUScene::ProbeAtlasInfo const& info, uint3 p, uint32_t count)
        {
            const uint32_t tile = Linear(p / 4u, info.extent / 4u);
            if (!ImGui::BeginTooltip())
                return;
            ImGui::Text("Atlas (%u, %u, %u)   Tile %u", p.x, p.y, p.z, tile);
            if (tile >= count)
                ImGui::TextDisabled("Outside this volume");
            else
            {
                uint32_t relative = tile;
                uint32_t coarse = count - uint32_t(field.bricks.size());
                auto const& data = relative < coarse ? field.sparse->tiles[relative] : field.bricks[relative - coarse];
                uint32_t id = data.index[Linear(p % 4u, uint3(4))];
                ImGui::Text("Probe %u%s", id, field.ProbeValid(id) ? "" : " (invalid)");
                if (relative >= coarse)
                    ImGui::Text("Brick %u", relative - coarse);
            }
            ImGui::EndTooltip();
        }
    } // namespace

    void ProbePreview::DrawField(Workspace& w)
    {
        const char* title = "Baked irradiance preview";
        const bool compact =
            ImGui::GetContentRegionAvail().x < ImGui::CalcTextSize(title).x + ImGui::GetTreeNodeToLabelSpacing();
        if (!ImGui::TreeNode("Baked irradiance preview", "%s", compact ? "APV preview" : title))
            return;
        auto const& scene = *w.scene;
        auto const& r = scene.probes;
        if (w.bakingProbes && (w.requestProbeBake || w.probeBake.Active()))
            ImGui::TextDisabled("Baking irradiance...");
        else if (!r.field)
            ImGui::TextDisabled("No baked field.");
        else if (!scene.ProbeGridMatches())
            ImGui::TextWrapped("Bake again to preview the new bounds.");
        else if (w.publishedProbes != r.field || !scene.gpu->GetProbeVolumeCount())
            ImGui::TextDisabled("Waiting for the published field.");
        else
        {
            if (selectedField != scene.probeHandle)
            {
                selectedField = scene.probeHandle;
                selected = r.field->grid.counts / 2u;
                if (BaseProbeAt(*r.field, selected) == ~0u)
                    selected = r.field->sparse->vertices[r.field->BaseCount() / 2];
                slices[kAtlasSlice] = slices[kVisibilitySlice] = brick = -1;
            }
            if (compact)
                ImGui::Unindent();
            DrawSlices(w, *r.field, scene.gpu->GetProbeAtlasInfo());
            if (compact)
                ImGui::Indent();
        }
        ImGui::TreePop();
    }

    void ProbePreview::DrawSlices(Workspace& w, FProbeVolume const& field, GPUScene::ProbeAtlasInfo const& info)
    {
        auto const& grid = field.grid;
        const bool compact = ImGui::GetContentRegionAvail().x < UI::Pixels(160);
        if (compact)
            ImGui::SetNextItemWidth(-1);
        else
            UI::Property("View");
        ImGui::Combo("##view", &mode, "Irradiance\0SH atlas\0Visibility\0");
        const bool light = mode == kIrradianceSlice, atlas = mode == kAtlasSlice;
        ProbePreviewPush pc{.source = info.row, .mode = uint32_t(mode)};
        if (light)
        {
            pc.shape = grid.counts;
            AxisButtons(normal, true);
            pc.normal = uint32_t(normal);
        }
        else if (atlas)
        {
            pc.shape = info.extent;
            pc.tileCount = field.CoarseTileCount() + uint32_t(field.bricks.size());
            ImGui::TextWrapped("Atlas %u x %u x %u    %u tiles", pc.shape.x, pc.shape.y, pc.shape.z, pc.tileCount);
            constexpr const char* names[] = {"L0",        "L1 Y",      "L1 Z",          "L1 X",       "L2 XY",
                                             "L2 YZ",     "L2 Z2",     "L2 XZ",         "L2 X2 - Y2", "Sky L0",
                                             "Sky L1 Y",  "Sky L1 Z",  "Sky L1 X",      "Sky L2 XY",  "Sky L2 YZ",
                                             "Sky L2 Z2", "Sky L2 XZ", "Sky L2 X2 - Y2"};
            int count = field.transfer.empty() ? 9 : 18;
            if (coefficient >= count)
                coefficient = 0;
            UI::Property("Coefficient");
            ImGui::Combo("##coefficient", &coefficient, names, count);
            pc.coefficient = uint32_t(coefficient);
            if (coefficient < 9)
            {
                UI::Property("Channel");
                ImGui::Combo("##channel", &channel, "RGB\0R\0G\0B\0");
                pc.channel = uint32_t(channel);
            }
            ImGui::Checkbox("Brick outlines", &outlines);
            pc.outlines = outlines;
            if (coefficient % 9)
                ImGui::TextWrapped("Mid-gray is zero. Exposure scales the signed values.");
        }
        else
        {
            if (field.cellVisibility.empty() && field.cellValidity.empty())
            {
                ImGui::TextWrapped("Uniform field. All corners are valid.");
                return;
            }
            if (!field.bricks.empty())
            {
                UI::Property("Brick");
                ImGui::SliderInt("##brick", &brick, -1, int(field.bricks.size()) - 1, brick < 0 ? "Base grid" : "%d",
                                 clampSlider);
                ImGui::SetItemTooltip("Select -1 for the base grid or a brick index for its 3 x 3 x 3 cells.");
            }
            pc.octants = field.cellVisibility.empty() ? 1u : 2u;
            pc.shape = (brick < 0 ? grid.counts - 1u : uint3(3)) * pc.octants;
            pc.cellBase = brick < 0 ? 0u : uint32_t(field.cells.size()) + 27u * uint32_t(brick);
            ImGui::TextWrapped("%s   Dark to blue shows 0 to 8 visible corners.",
                               pc.octants == 2 ? "Octant visibility." : "Cell validity.");
        }
        if (light || atlas)
        {
            float& ev = atlas ? atlasEV : fieldEV;
            Exposure(ev);
            pc.exposure = std::exp2(ev);
        }
        int& axis = axes[mode];
        bool axisChanged = AxisButtons(axis, false);
        const int u = axis == 0 ? 1 : 0, v = axis == 2 ? 1 : 2;
        int last = int(pc.shape[axis]) - 1;
        int& slice = slices[mode];
        if (light)
            slice = int(selected[axis]);
        else if (atlas)
        {
            if (slice < 0 || axisChanged || atlasExtent != info.extent)
                slice = AtlasSlices(info, pc.tileCount, axis).Middle();
            atlasExtent = info.extent;
        }
        else if (slice < 0 || axisChanged)
            slice = last / 2;
        slice = std::min(slice, last);
        UI::Property("Slice");
        ImGui::SliderInt("##slice", &slice, 0, last, "%d", clampSlider);
        pc.slice = uint32_t(slice);
        pc.axis = uint32_t(axis);
        if (compact)
            ImGui::TextDisabled("%c right   %c down", "XYZ"[u], "XYZ"[v]);
        else
            ImGui::TextDisabled("%c right   %c down    %d / %d", "XYZ"[u], "XYZ"[v], slice, last);

        const float width = std::max(1.f, ImGui::GetContentRegionAvail().x);
        float3 extent = light ? grid.upper - grid.lower : float3(pc.shape);
        float aspect = extent[u] / extent[v];
        ImVec2 size{width * std::min(1.f, aspect), width * std::min(1.f, 1.f / aspect)};
        if (atlas && !AtlasSlices(info, pc.tileCount, axis).Contains(pc.slice))
        {
            float top = ImGui::GetCursorPosY();
            ImGui::TextWrapped("No tiles from this volume on slice %d.", slice);
            if (ImGui::SmallButton("Show volume"))
                slice = -1;
            ImGui::Dummy({0, std::max(0.f, top + size.y - ImGui::GetCursorPosY())});
            return;
        }
        auto origin = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##sliceImage", size);
        bool visible = ImGui::IsItemVisible();
        if (light)
            selected[axis] = pc.slice;
        if (ImGui::IsItemHovered())
        {
            auto pos = ImGui::GetMousePos();
            float2 uv = clamp(float2((pos.x - origin.x) / size.x, (pos.y - origin.y) / size.y), 0.f, 1.f);
            uint3 p{};
            p[axis] = pc.slice;
            if (light)
            {
                p[u] = uint32_t(std::round(uv.x * (pc.shape[u] - 1)));
                p[v] = uint32_t(std::round(uv.y * (pc.shape[v] - 1)));
                if (ImGui::IsItemClicked())
                    selected = p;
                auto id = BaseProbeAt(field, p);
                if (id == ~0u)
                    ImGui::SetTooltip("No probe at (%u, %u, %u)", p.x, p.y, p.z);
                else
                    ImGui::SetTooltip("Click to inspect base probe %u at (%u, %u, %u)", id, p.x, p.y, p.z);
            }
            else
            {
                // Match the center of the nearest preview texel, including at tile boundaries.
                uv = (min(floor(uv * float(kPreviewSide)), float(kPreviewSide - 1)) + .5f) / float(kPreviewSide);
                p[u] = uint32_t(uv.x * pc.shape[u]);
                p[v] = uint32_t(uv.y * pc.shape[v]);
                if (atlas)
                    AtlasTooltip(field, info, p, pc.tileCount);
                else
                    VisibilityTooltip(field, pc, p);
            }
        }
        if (light)
        {
            auto id = BaseProbeAt(field, selected);
            pc.index = id != ~0u && field.ProbeValid(id) ? id : ~0u;
            float3 world = grid.axes * (grid.lower + float3(selected) * grid.Step());
            if (id == ~0u)
                ImGui::TextWrapped("No probe at (%.2f, %.2f, %.2f) m", world.x, world.y, world.z);
            else
                ImGui::TextWrapped("Probe %u%s    World (%.2f, %.2f, %.2f) m", id, pc.index == ~0u ? " (invalid)" : "",
                                   world.x, world.y, world.z);
        }
        bool cross = light && pc.index != ~0u;
        if (visible || (cross && ImGui::IsRectVisible({width, width * .75f})))
        {
            volume.Render(w, true, pc, info.hash);
            auto* draw = ImGui::GetWindowDrawList();
            draw->AddImage(volume.image, origin, {origin.x + size.x, origin.y + size.y}, {0, 0}, {1, sliceEnd});
            if (light)
            {
                ImVec2 center{origin.x + size.x * selected[u] / (pc.shape[u] - 1),
                              origin.y + size.y * selected[v] / (pc.shape[v] - 1)};
                draw->AddCircle(center, UI::Pixels(4), IM_COL32_BLACK, 16, UI::Pixels(3));
                draw->AddCircle(center, UI::Pixels(4), cross ? IM_COL32_WHITE : IM_COL32(255, 90, 80, 255), 16);
            }
            if (cross)
                Cross(volume.image, width, true);
        }
        else if (cross)
            ImGui::Dummy({width, width * .75f});
    }
} // namespace Editor
