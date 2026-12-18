#include "LightmapInspector.hpp"
#include <RenderCore/ImmediateContext.hpp>
#include <filesystem>
#include "Style.hpp"
#include "Workspace.hpp"

namespace Editor
{
    namespace
    {
        enum Layer
        {
            Unlit,
            Irradiance,
            Direction,
            DC,
            BandX,
            BandY,
            BandZ,
            Charts,
            Coverage,
            GatherSamples,
            GatherError,
            CacheReuse
        };
        constexpr const char* layers[] = {"Unlit",    "Irradiance",     "Direction",    "SH L0",
                                          "SH L1 X",  "SH L1 Y",        "SH L1 Z",      "Charts",
                                          "Coverage", "Gather samples", "Gather error", "Cache reuse"};
        struct AtlasDisplay
        {
            int layer{}, channel{};
            bool padding{true}, edges{};
            float ev{};
            bool operator==(AtlasDisplay const&) const = default;
        };

        float3 ReadPixel(LightmapResult const& data, size_t i, int layer)
        {
            if (layer == Unlit)
                return float3(data.unlit[i]);
            uint32_t chart = data.charts[i];
            if (layer == Coverage)
                return chart & Asset::LightmapPadding ? float3(1, .59f, .2f) : float3(.28f, .8f, .74f);
            if (layer == Charts)
            {
                auto h = (chart & ~Asset::LightmapPadding) * 0x9e3779b9u;
                return .22f + float3(h & 255u, h >> 8 & 255u, h >> 16 & 255u) * (.78f / 255);
            }
            if (layer >= GatherSamples)
            {
                auto& t = data.debug.texels[i];
                const float3 low(.19f, .31f, .66f), met(.32f, .71f, .67f), high(.98f, .61f, .23f);
                if (layer == GatherError)
                {
                    if (t.errorRatio < 0)
                        return float3(.35f);
                    return t.converged ? mix(low, met, std::min(1.f, t.errorRatio))
                                       : mix(high, float3(.79f, .14f, .21f), clamp(std::log2(t.errorRatio), 0.f, 1.f));
                }
                float f = layer == CacheReuse ? t.reusePermille * .001f : float(t.samples) / data.map.samples;
                return f < .5f ? mix(low, met, 2 * f) : mix(met, high, 2 * f - 1);
            }
            auto sh = data.map.texels[i].Unpack();
            switch (layer)
            {
            case Irradiance:
                return sh.reference;
            case Direction:
                return Asset::LightmapDirection(sh);
            case DC:
                return sh.dc;
            case BandX:
                return sh.x;
            case BandY:
                return sh.y;
            default:
                return sh.z;
            }
        }

        bool ChartEdge(LightmapResult const& data, size_t i)
        {
            auto n = data.map.size;
            auto id = data.charts[i];
            if (id & Asset::LightmapPadding)
                return false;
            return i % n == 0 || i % n == n - 1 || i < n || i + n >= data.charts.size() || data.charts[i - 1] != id ||
                data.charts[i + 1] != id || data.charts[i - n] != id || data.charts[i + n] != id;
        }

        void RenderAtlas(LightmapResult const& data, AtlasDisplay display, Vector<uint8_t>& pixels)
        {
            pixels.resize(data.charts.size() * 4);
            const float gain = std::exp2(display.ev);
            for (size_t i = 0; i < data.charts.size(); ++i)
            {
                auto* rgba = pixels.data() + i * 4;
                uint32_t id = data.charts[i];
                if (!id || ((display.layer >= GatherSamples || !display.padding) && (id & Asset::LightmapPadding)))
                {
                    rgba[0] = 16;
                    rgba[1] = 19;
                    rgba[2] = 23;
                }
                else if (display.edges && ChartEdge(data, i))
                {
                    rgba[0] = 255;
                    rgba[1] = 215;
                    rgba[2] = 108;
                }
                else
                {
                    auto rgb = ReadPixel(data, i, display.layer);
                    if (display.channel)
                        rgb = float3(rgb[display.channel - 1]);
                    if (display.layer == Unlit || display.layer == Irradiance || display.layer == DC)
                        Asset::LightmapRGBA(float4(rgb, 1), gain, rgba);
                    else
                    {
                        if (display.layer >= BandX && display.layer <= BandZ)
                            rgb = .5f + .5f * (rgb * gain) / (1.f + abs(rgb * gain));
                        for (int c = 0; c < 3; ++c)
                            rgba[c] = uint8_t(std::round(255 * clamp(rgb[c], 0.f, 1.f)));
                    }
                }
                rgba[3] = 255;
            }
        }
    } // namespace

    struct LightmapInspector
    {
        AtlasDisplay display, pending, shown;
        JobHandle worker;
        SharedPtr<Vector<uint8_t>> pixels;
        ImTextureID image{};
        float zoom{1};
        float2 center{.5f};
        int format{}, resolution{};

        ~LightmapInspector()
        {
            if (image)
                ImGui_ImplFoundation_RemoveImage(image);
        }

        void Update(Workspace& w, SharedPtr<const LightmapResult> const& data)
        {
            if (worker.IsValid())
            {
                if (!worker.IsDone())
                    return;
                if (worker.Status() == JobStatus::Completed && pending == display)
                {
                    const auto size = data->map.size;
                    RHITextureDesc desc{.usage = RHITextureUsageBits::SampledImage |
                                            RHITextureUsageBits::TransferDestination,
                                        .extent = {size, size, 1},
                                        .format = RHIResourceFormat::R8G8B8A8Unorm};
                    auto texture = ImmediateCreateTexture(w.device.Get(), desc, pixels->data(), pixels->size(),
                                                          RHITextureLayout::ShaderReadOnly);
                    auto view = texture->CreateTextureView(
                        {.format = desc.format, .range = RHITextureSubresourceRange::Create()});
                    if (image)
                        ImGui_ImplFoundation_RemoveImage(image);
                    image = ImGui_ImplFoundation_AddImage(view.Get(), ImGuiImplFoundationImageSamplerNearest);
                    shown = pending;
                }
                pixels.reset();
                worker = {};
            }
            if (image && shown == display)
                return;
            // Coalesce fast slider edits. A worker never touches ImGui, the live scene or GPU resources.
            pending = display;
            pixels = ConstructShared<Vector<uint8_t>>(GLOBAL_ALLOC, GLOBAL_ALLOC);
            worker = w.importJobs->CreateJob("Preview lightmap", [data, params = pending, dst = pixels]
                                             { RenderAtlas(*data, params, *dst); });
        }

        void DrawAtlas(Workspace& w, SharedPtr<const LightmapResult> const& data)
        {
            auto width = ImGui::GetContentRegionAvail().x;
            ImGui::SetNextItemWidth(std::max(UI::Pixels(88), width - UI::Pixels(140)));
            auto& d = data->debug;
            if (ImGui::BeginCombo("##Atlas layer", layers[display.layer]))
            {
                for (int i = 0; i < IM_ARRAYSIZE(layers); ++i)
                {
                    if (((i == GatherSamples || i == GatherError) && !d.stats.adaptive) ||
                        (i == CacheReuse && !d.stats.trainingPaths))
                        continue;
                    if (ImGui::Selectable(layers[i], display.layer == i))
                        display.layer = i;
                    if (display.layer == i)
                        ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(UI::Pixels(58));
            ImGui::BeginDisabled(display.layer >= Charts);
            if (display.layer >= Charts)
                display.channel = 0;
            ImGui::Combo("##Atlas channel", &display.channel, "RGB\0R\0G\0B\0");
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Fit"))
            {
                zoom = 1;
                center = float2(.5f);
            }
            ImGui::SameLine();
            ImGui::TextDisabled("%.1fx", zoom);
            display.ev = display.layer == Direction || display.layer >= Charts ? 0 : w.lightmapEV;

            float available = ImGui::GetContentRegionAvail().y - 2 * ImGui::GetFrameHeightWithSpacing();
            float side = std::max(1.f, std::min(width, std::max(UI::Pixels(170), available)));
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (width - side) * .5f);
            auto origin = ImGui::GetCursorScreenPos();
            ImGui::InvisibleButton("##Atlas", {side, side});
            Update(w, data);
            auto& io = ImGui::GetIO();
            float2 mouse = float2(io.MousePos.x - origin.x, io.MousePos.y - origin.y) / side - .5f;
            bool hovered = ImGui::IsItemHovered();
            if (hovered)
            {
                ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
                float next = std::clamp(zoom * std::exp2(io.MouseWheel * .25f), 1.f, 128.f);
                center += mouse * (1.f / zoom - 1.f / next);
                zoom = next;
            }
            if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0))
                center -= float2(io.MouseDelta.x, io.MouseDelta.y) / (side * zoom);
            float half = .5f / zoom;
            center = clamp(center, float2(half), float2(1 - half));
            auto* draw = ImGui::GetWindowDrawList();
            ImVec2 end{origin.x + side, origin.y + side};
            if (image)
                draw->AddImage(image, origin, end, {center.x - half, center.y - half},
                               {center.x + half, center.y + half});
            else
                draw->AddRectFilled(origin, end, IM_COL32(16, 19, 23, 255));
            if (!image || shown != display)
                draw->AddText({origin.x + 8, origin.y + 8}, IM_COL32_WHITE, "Updating...");
            if (hovered && image && shown == display)
            {
                auto n = data->map.size;
                auto p = uint2(clamp((center + mouse / zoom) * float(n), float2(0), float2(n - 1)));
                size_t i = p.y * n + p.x;
                auto id = data->charts[i];
                ImGui::BeginTooltip();
                ImGui::Text("(%u, %u)   %s", p.x, p.y,
                            !id ? "Empty"
                                : id & Asset::LightmapPadding ? "Padding"
                                                              : "Covered");
                if (id)
                {
                    ImGui::Text("Chart %u", id & ~Asset::LightmapPadding);
                    if (display.layer < Charts)
                    {
                        auto rgb = ReadPixel(*data, i, display.layer);
                        ImGui::Text("%s   %.5g   %.5g   %.5g", layers[display.layer], rgb.x, rgb.y, rgb.z);
                    }
                    if (!(id & Asset::LightmapPadding) && !d.texels.empty())
                    {
                        auto& t = d.texels[i];
                        ImGui::Text("Gather %u spp%s", unsigned(t.samples),
                                    !d.stats.adaptive ? ""
                                        : t.converged ? "    Met target"
                                                      : "    Capped");
                        if (d.stats.trainingPaths)
                            ImGui::Text("Cache reuse %.1f%%", t.reusePermille * .1);
                        if (d.stats.adaptive)
                        {
                            if (t.errorRatio >= 0)
                                ImGui::Text("Worst error %.3gx tolerance", t.errorRatio);
                            else
                                ImGui::TextDisabled("No complete test at final sample count");
                            ImGui::TextDisabled("RSE %.2f%%    Absolute %.2g", 100 * d.gatherTarget, d.absoluteError);
                        }
                    }
                    auto u = data->unlit[i];
                    if (display.layer != Unlit)
                        ImGui::Text("Unlit   %.5g   %.5g   %.5g", u.x, u.y, u.z);
                }
                ImGui::EndTooltip();
            }
            bool padding = display.padding && display.layer < GatherSamples;
            ImGui::BeginDisabled(display.layer >= GatherSamples);
            if (ImGui::Checkbox("Show padding", &padding))
                display.padding = padding;
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::Checkbox("Chart edges", &display.edges);
            if (display.layer == GatherError)
            {
                ImGui::TextDisabled("Blue / teal met target    Orange / red above");
                ImGui::SetItemTooltip(
                    "Worst standard error divided by its allowed error across L0, L1 and the cosine reference.\n"
                    "1x is the threshold. Red starts at 2x. Gray means no final estimate.");
            }
            else if (display.layer == GatherSamples)
                ImGui::TextDisabled("Blue 0    Teal %g    Orange %u spp", .5 * d.limit, d.limit);
            else if (display.layer == CacheReuse)
                ImGui::TextDisabled("Blue 0%%    Teal 50%%    Orange 100%%");
            else if (display.layer == Coverage)
                ImGui::TextDisabled("Teal = covered    Orange = padding");
            else if (display.layer >= BandX && display.layer <= BandZ)
                ImGui::TextDisabled("Signed SH coefficients. Mid-gray = zero.");
            else
                ImGui::TextDisabled("Wheel to zoom    Drag to pan    Hover to inspect");
        }
    };

    namespace
    {
        using File = Asset::LightmapFile;
        struct ExportOption
        {
            SDL_DialogFileFilter filter;
            File format;
            const char* name;
            const char* help;
            bool set{};
        };
        constexpr ExportOption options[] = {
            {{"Unlit GLB", "glb"},
             File::UnlitGLB,
             "Unlit.glb",
             "One static mesh with an embedded PNG. Only baked receivers are exported."},
            {{"Unlit PNG", "png"}, File::UnlitPNG, "Unlit.png", "Diffuse color and emission, tone mapped to sRGB."},
            {{"Unlit EXR", "exr"},
             File::UnlitEXR,
             "Unlit.exr",
             "Linear diffuse color and emission with material alpha."},
            {{"Irradiance EXR", "exr"}, File::Irradiance, "Irradiance.exr", "Linear irradiance divided by pi."},
            {{"Direction EXR", "exr"},
             File::Direction,
             "Direction.exr",
             "World-space direction and normal response. Pair with Irradiance EXR."},
            {{"Native SH", "flm"},
             File::Native,
             "Lighting.flm",
             "SH coefficients, receiver bindings and atlas UVs for this bake."},
            {{"All files + UV manifest", nullptr},
             File::UnlitGLB,
             nullptr,
             "Choose a parent folder. A new Lightmap folder will contain the exports, UVs and manifest.",
             true}};
    } // namespace

    struct LightmapExportJob
    {
        WeakPtr<const LightmapResult> source;
        int option{};
        uint32_t size{};
        float ev{};
        String path, error;
        std::atomic<bool> selected{};
        JobHandle worker;

        static void SDLCALL Selected(void* user, const char* const* files, int)
        {
            // SDL can invoke the callback on another thread, even after the workspace closed.
            UniquePtr<SharedPtr<LightmapExportJob>> owner(static_cast<SharedPtr<LightmapExportJob>*>(user),
                                                          StlDeleter<SharedPtr<LightmapExportJob>>{GLOBAL_ALLOC});
            auto& job = **owner;
            if (!files)
                job.error = SDL_GetError();
            else if (*files)
                job.path = *files;
            job.selected = true;
        }

        void Write(LightmapResult const& result)
        {
            auto& choice = options[option];
            Asset::FImportedScene scene;
            if (choice.format != File::Native && !result.Expand(scene, error))
                return;
            if (choice.set)
            {
                std::error_code ec;
                for (int suffix = 1;; ++suffix)
                {
                    auto folder = suffix == 1 ? Format("{}/Lightmap", path) : Format("{}/Lightmap-{}", path, suffix);
                    if (std::filesystem::create_directory(std::filesystem::u8path(folder.c_str()), ec))
                    {
                        path = std::move(folder);
                        break;
                    }
                    if (ec)
                    {
                        error = Format("Cannot create export folder in {}.", path);
                        return;
                    }
                }
                if (!Asset::ExportLightmapSet(path.c_str(), scene, result.map, size, ev, error))
                    return;
                auto native = Format("{}/Lighting.flm", path);
                if (!SaveLightmap(native.c_str(), result.map))
                    error = Format("Cannot write {}.", native);
                return;
            }
            auto ext = Format(".{}", choice.filter.pattern);
            if (path.size() < ext.size() || SDL_strcasecmp(path.c_str() + path.size() - ext.size(), ext.c_str()))
            {
                path += ext;
                // The native dialog could not confirm overwriting the amended filename.
                std::error_code ec;
                if (std::filesystem::exists(std::filesystem::u8path(path.c_str()), ec) || ec)
                {
                    error = Format("Select {} explicitly or choose a new filename.", path);
                    return;
                }
            }
            if (!Asset::ExportLightmapFile(path.c_str(), choice.format, scene, result.map, size, ev, error) &&
                error.empty())
                error = Format("Cannot export {}.", path);
        }
    };

    void Workspace::AdvanceLightmapExport()
    {
        auto job = lightmapExport;
        if (!job->selected)
            return;
        if (!job->worker.IsValid())
        {
            if (!job->path.empty())
            {
                auto source = job->source.lock();
                if (!source || source != LightmapData())
                    job->error = "The bake changed while choosing a destination. Select the current result again.";
                else
                {
                    // The handle retains the callable until the last handle is released.
                    job->worker = importJobs->CreateJob("Export lightmap",
                                                        [weak = WeakPtr<LightmapExportJob>(job), source]
                                                        {
                                                            if (auto active = weak.lock())
                                                                active->Write(*source);
                                                        });
                    return;
                }
            }
        }
        else if (!job->worker.IsDone())
            return;
        else if (job->worker.Status() != JobStatus::Completed)
            job->error = "The export worker failed.";
        if (!job->error.empty())
            error = Format("Lightmap export failed. {}", job->error);
        else if (!job->path.empty())
        {
            LOG(Editor, LogInfo, "Exported lightmap to {}", job->path);
            if (job->source.lock() == LightmapData() && lightmap)
                lightmapStatus = Format("Saved {}", job->path);
        }
        lightmapExport.reset();
    }

    void DrawLightmapInspector(Workspace& w, SharedPtr<const LightmapResult> const& result)
    {
        if (!w.lightmapInspector)
            w.lightmapInspector = ConstructShared<LightmapInspector>(GLOBAL_ALLOC);
        auto& ui = *w.lightmapInspector;
        if (ImGui::CollapsingHeader("Atlas preview", ImGuiTreeNodeFlags_DefaultOpen))
            ui.DrawAtlas(w, result);

        if (!ImGui::BeginPopup("Export lightmap"))
            return;
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + UI::Pixels(294));
        ImGui::SeparatorText("Export lightmap");
        ImGui::SetNextItemWidth(UI::Pixels(172));
        if (ImGui::BeginCombo("Format", options[ui.format].filter.name))
        {
            for (int i = 0; i < IM_ARRAYSIZE(options); ++i)
                if (ImGui::Selectable(options[i].filter.name, ui.format == i))
                    ui.format = i;
            ImGui::EndCombo();
        }
        auto& choice = options[ui.format];
        uint32_t size = result->map.size;
        bool unlit =
            choice.format == File::UnlitGLB || choice.format == File::UnlitPNG || choice.format == File::UnlitEXR;
        if (unlit)
        {
            ImGui::SetNextItemWidth(UI::Pixels(172));
            if (ImGui::BeginCombo(choice.set ? "Unlit size" : "Resolution",
                                  ui.resolution ? Format("{} x {}", ui.resolution, ui.resolution).c_str() : "Original"))
            {
                for (int n : {0, 128, 256, 512, 1024, 2048, 4096})
                    if (n != int(size) &&
                        ImGui::Selectable(n ? Format("{} x {}", n, n).c_str() : "Original", n == ui.resolution))
                        ui.resolution = n;
                ImGui::EndCombo();
            }
            if (ui.resolution)
                size = ui.resolution;
        }
        bool sdr = choice.format == File::UnlitGLB || choice.format == File::UnlitPNG;
        if (sdr)
        {
            ImGui::SetNextItemWidth(UI::Pixels(172));
            ImGui::SliderFloat("Exposure", &w.lightmapEV, -8.f, 8.f, "%+.2f EV", ImGuiSliderFlags_AlwaysClamp);
        }
        ImGui::TextUnformatted(choice.help);
        ImGui::BeginDisabled(bool(w.lightmapExport) || bool(w.lightmapJob));
        if (ImGui::Button(choice.set ? "Choose folder..." : "Save as..."))
        {
            ImGui::CloseCurrentPopup();
            auto job = w.lightmapExport = ConstructShared<LightmapExportJob>(GLOBAL_ALLOC);
            job->source = result;
            job->option = ui.format;
            job->ev = w.lightmapEV;
            job->size = size;
            auto* user = Construct<SharedPtr<LightmapExportJob>>(GLOBAL_ALLOC, job);
            if (choice.set)
                SDL_ShowOpenFolderDialog(LightmapExportJob::Selected, user, w.window, nullptr, false);
            else
                SDL_ShowSaveFileDialog(LightmapExportJob::Selected, user, w.window, &choice.filter, 1, choice.name);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("%u x %u   %zu receivers", size, size, result->map.bindings.size());
        ImGui::PopTextWrapPos();
        ImGui::EndPopup();
    }
} // namespace Editor
