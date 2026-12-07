#include <imgui_internal.h>
#include "Style.hpp"
#include "AssetDrag.hpp"
#include "Workspace.hpp"
#if defined(_WIN32)
#include <windows.h>

#include <shellapi.h>
#include <shlobj.h>
#endif

namespace Editor
{
    namespace
    {
        bool Placeable(ProjectAsset const& asset, ModelPart const* part)
        {
            return asset.type == AssetType::Model && asset.catalog &&
                (!part || part->type == PartType::Scene || part->type == PartType::Mesh);
        }

#if defined(_WIN32)
        constexpr char revealLabel[] = "Show in Explorer";
#elif defined(__APPLE__)
        constexpr char revealLabel[] = "Reveal in Finder";
        constexpr char openCommand[] = "open";
#else
        constexpr char revealLabel[] = "Open Containing Folder";
        constexpr char openCommand[] = "xdg-open";
#endif

#if !defined(_WIN32)
        void LaunchExternal(char const** args, String& error)
        {
            // A GUI launch may leave the Editor without console handles for the child to inherit.
            auto props = SDL_CreateProperties();
            SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, args);
            SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);
            auto* process = SDL_CreateProcessWithProperties(props);
            SDL_DestroyProperties(props);
            if (process)
                SDL_DestroyProcess(process);
            else
                error = SDL_GetError();
        }
#endif

        void RevealSource(String const& path, String& error)
        {
#if defined(_WIN32)
            auto native = std::filesystem::u8path(path.c_str());
            PIDLIST_ABSOLUTE item = nullptr;
            HRESULT result = SHParseDisplayName(native.make_preferred().c_str(), nullptr, &item, 0, nullptr);
            if (SUCCEEDED(result))
            {
                result = SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
                CoTaskMemFree(item);
            }
            if (FAILED(result))
                error = Format("Could not show {} in Explorer (0x{:08X}).", path, uint32_t(result));
#elif defined(__APPLE__)
            char const* args[]{openCommand, "-R", path.c_str(), nullptr};
            LaunchExternal(args, error);
#else
            auto folder = std::filesystem::u8path(path.c_str()).parent_path();
            char const* args[]{openCommand, folder.c_str(), nullptr};
            LaunchExternal(args, error);
#endif
        }
    } // namespace

    void Workspace::RequestAsset(char const* path, bool copy)
    {
        if (!library || !DocumentReady())
            return;
        auto request = ConstructUnique<AssetLoad>(GLOBAL_ALLOC, AssetLoad::Kind::ProjectImport, path);
        request->copySource = copy;
        request->projectAsset = library->At(std::filesystem::u8path(path));
        if (request->projectAsset)
        {
            auto const& asset = *request->projectAsset;
            if (asset.type == AssetType::Environment && scene->environmentAsset == asset.id)
            {
                Open(path, environmentPathEvent);
                return;
            }
            if (asset.type == AssetType::Texture)
                for (auto& texture : scene->textures)
                    if (texture.assetID == asset.id)
                        request->data.textures.push_back(texture);
            library->SetStatus(asset.id, "Importing");
        }
        else if (!copy)
        {
            error = "This source is missing from the asset index. Refresh the Assets view.";
            return;
        }
        StartLoad(std::move(request));
    }

    void Workspace::AddModel(ProjectAsset const& asset, String const& localID, Optional<float3> placement)
    {
        auto load = ConstructUnique<AssetLoad>(GLOBAL_ALLOC, AssetLoad::Kind::Append, library->Source(asset).c_str());
        load->projectAsset = asset;
        load->modelPart = localID;
        load->placement = placement;
        StartLoad(std::move(load));
    }

    void Workspace::CopyMaterial(ProjectAsset const& asset, String const& localID, uint64_t slot)
    {
        auto load =
            ConstructUnique<AssetLoad>(GLOBAL_ALLOC, AssetLoad::Kind::ProjectImport, library->Source(asset).c_str());
        load->projectAsset = asset;
        load->modelPart = localID;
        load->targetID = slot;
        StartLoad(std::move(load));
    }

    void Workspace::ViewportDropTarget(int index, ImVec2 origin, ImVec2 size)
    {
        auto* payload = ImGui::GetDragDropPayload();
        if (!payload || !payload->IsDataType(assetPayload) || payload->DataSize != sizeof(DraggedAsset) ||
            !DocumentReady() || !loads.empty() || still)
            return;
        DraggedAsset drag;
        std::memcpy(&drag, payload->Data, sizeof(drag));
        if (drag.document != documentGeneration || !ImGui::BeginDragDropTarget())
            return;
        auto asset = library->Find(drag.source);
        auto* part = asset && asset->catalog ? asset->catalog->Find(drag.part) : nullptr;
        bool material = part && part->type == PartType::Material;
        if (asset && (!drag.part[0] || part) &&
            (Placeable(*asset, part) || material || asset->type == AssetType::Environment))
        {
            if (auto* accepted = ImGui::AcceptDragDropPayload(assetPayload, ImGuiDragDropFlags_AcceptBeforeDelivery))
            {
                auto mouse = ImGui::GetMousePos();
                if (asset->type != AssetType::Environment)
                {
                    auto* draw = ImGui::GetWindowDrawList();
                    draw->AddCircle(mouse, UI::Pixels(7), ImGui::GetColorU32(ImGuiCol_CheckMark), 20, UI::Pixels(2));
                }
                if (accepted->IsDelivery())
                {
                    Focus(index);
                    CancelPicks();
                    if (asset->type == AssetType::Environment)
                        Open(library->Source(*asset).c_str(), environmentPathEvent);
                    else
                    {
                        auto& view = views.at(index);
                        view.assetDrop = CameraView::AssetDrop{documentGeneration, asset->id, drag.part, material};
                        view.pickVolumeBounds = false;
                        view.pickX =
                            std::clamp(int((mouse.x - origin.x) * view.extent.x / size.x), 0, int(view.extent.x) - 1);
                        view.pickY =
                            std::clamp(int((mouse.y - origin.y) * view.extent.y / size.y), 0, int(view.extent.y) - 1);
                    }
                }
            }
        }
        ImGui::EndDragDropTarget();
    }

    void Workspace::FinishViewportDrop(CameraView& view)
    {
        auto drop = std::move(*view.assetDrop);
        view.CancelPick();
        if (!DocumentReady() || drop.document != documentGeneration)
            return;
        auto asset = library->Find(drop.asset);
        if (!asset)
            error = "The dropped asset is no longer in this project.";
        else if (drop.material)
        {
            if (drop.slot)
                CopyMaterial(*asset, drop.part, drop.slot);
            else
                LOG(Editor, LogInfo, "Drop a material on a visible mesh to assign it.");
        }
        else if (std::isfinite(drop.point.x) && std::isfinite(drop.point.y) && std::isfinite(drop.point.z))
            AddModel(*asset, drop.part, drop.point);
        else
            error = "Could not resolve a placement point in this view.";
    }

    void Workspace::ChooseAssets()
    {
        static constexpr SDL_DialogFileFilter filter{"Project assets", "gltf;glb;png;jpg;jpeg;tga;bmp;hdr;lua;wav"};
        SDL_ShowOpenFileDialog(
            [](void* generation, char const* const* files, int)
            {
                if (!files || !*files)
                    return;
                SDL_Event event{};
                event.type = SDL_EVENT_USER;
                event.user.code = projectImportEvent;
                event.user.data1 = SDL_strdup(files[0]);
                event.user.data2 = generation;
                if (!SDL_PushEvent(&event))
                    SDL_free(event.user.data1);
            },
            reinterpret_cast<void*>(uintptr_t(documentGeneration)), window, &filter, 1, nullptr, false);
    }

    void Workspace::DrawAssets()
    {
        if (auto* analysis = ImGui::FindWindowByName("Render graph###Analysis"); analysis && analysis->DockId)
            ImGui::SetNextWindowDockID(analysis->DockId, ImGuiCond_FirstUseEver);
        if (revealImport)
            ImGui::SetNextWindowFocus();
        if (!UI::BeginPanel("Assets"))
        {
            ImGui::End();
            return;
        }
        const bool ready = DocumentReady() && loads.empty();
        static constexpr char const* filters[] = {"All assets", "Scene",       "Mesh",           "Material",
                                                  "Texture",    "Skin",        "Animation Clip", "Model",
                                                  "Lua script", "Environment", "Audio"};
        bool refilter = false;
        if (ImGui::BeginMenuBar())
        {
            ImGui::SetNextItemWidth(UI::Pixels(180));
            refilter = ImGui::InputTextWithHint("##assets", "Search assets", assetSearch.data(), assetSearch.size());
            ImGui::SetNextItemWidth(UI::Pixels(135));
            refilter |= ImGui::Combo("##assetType", &assetFilter, filters, IM_ARRAYSIZE(filters));
            ImGui::BeginDisabled(!ready || !library);
            if (ImGui::Button("Import..."))
                ChooseAssets();
            if (ImGui::Button("Refresh"))
                library->Scan(error);
            ImGui::EndDisabled();
            ImGui::EndMenuBar();
        }
        if (ImGui::BeginTable("Project assets", 3,
                              ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY))
        {
            ImGui::TableSetupColumn("Source", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, UI::Pixels(90));
            ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, UI::Pixels(120));
            ImGui::TableHeadersRow();
            auto assets = library->Entries();
            const bool filtering = assetFilter || assetSearch[0];
            static constexpr char const* sourceTypes[] = {"Model", "Texture", "Environment", "Lua script", "Audio"};
            if (refilter || assets != shownAssets)
            {
                filteredAssets.clear();
                auto matches = [&](String const& name)
                { return !assetSearch[0] || ImStristr(name.c_str(), nullptr, assetSearch.data(), nullptr); };
                for (size_t i = 0; i < assets->size(); ++i)
                {
                    auto const& asset = (*assets)[i];
                    bool pathMatches = matches(asset.path);
                    auto parent = filteredAssets.size();
                    filteredAssets.push_back({i, nullptr});
                    if (asset.catalog && (filtering || expandedAssets.contains(asset.id)))
                        for (auto const& part : asset.catalog->parts)
                            if (part.type <= PartType::Clip && (!assetFilter || assetFilter == int(part.type) + 1) &&
                                (pathMatches || matches(part.name) || (part.type == PartType::Clip && matches(part.detail))))
                                filteredAssets.push_back({i, &part});
                    if (parent + 1 == filteredAssets.size() &&
                        (!pathMatches ||
                         (assetFilter && std::strcmp(filters[assetFilter], sourceTypes[size_t(asset.type)]))))
                        filteredAssets.pop_back();
                }
                shownAssets = assets;
            }
            ImGuiListClipper clipper;
            clipper.Begin(int(filteredAssets.size()));
            int revealRow = -1;
            if (std::exchange(revealImport, false))
                for (int i = 0; i < int(filteredAssets.size()); ++i)
                    if ((*assets)[filteredAssets[i].asset].id == selectedAsset)
                    {
                        revealRow = i;
                        clipper.IncludeItemByIndex(i);
                        break;
                    }
            while (clipper.Step())
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                {
                    auto [index, part] = filteredAssets[i];
                    auto const& asset = (*assets)[index];
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::PushID(asset.id.c_str());
                    if (part)
                        ImGui::Indent();
                    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_OpenOnArrow |
                        ImGuiTreeNodeFlags_SpanAllColumns;
                    if (selectedAsset == asset.id && (part ? selectedPart == part->id : selectedPart.empty()))
                        flags |= ImGuiTreeNodeFlags_Selected;
                    const bool branch = !part && asset.catalog;
                    if (branch)
                        ImGui::SetNextItemOpen(filtering || expandedAssets.contains(asset.id), ImGuiCond_Always);
                    else
                        flags |= ImGuiTreeNodeFlags_Leaf;
                    bool open = ImGui::TreeNodeEx(part ? part->id.c_str() : "source", flags, "%s",
                                                  part ? part->name.c_str() : asset.path.c_str());
                    if (i == revealRow)
                        ImGui::SetScrollHereY();
                    if (branch && !filtering && ImGui::IsItemToggledOpen())
                    {
                        if (open)
                            expandedAssets.insert(asset.id);
                        else
                            expandedAssets.erase(asset.id);
                        shownAssets.reset();
                    }
                    bool selected = ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen();
                    const bool script = asset.type == AssetType::Script;
                    bool openScript = script && selected && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
                    bool audio = asset.type == AssetType::Audio;
                    bool place = Placeable(asset, part);
                    bool material = part && part->type == PartType::Material;
                    bool clip = part && part->type == PartType::Clip;
                    if (ready && !still &&
                        (place || material || clip || audio || asset.type == AssetType::Environment) &&
                        ImGui::BeginDragDropSource())
                    {
                        DraggedAsset drag{documentGeneration};
                        SDL_strlcpy(drag.source, asset.id.c_str(), sizeof(drag.source));
                        if (part)
                            SDL_strlcpy(drag.part, part->id.c_str(), sizeof(drag.part));
                        ImGui::SetDragDropPayload(assetPayload, &drag, sizeof(drag), ImGuiCond_Once);
                        ImGui::TextUnformatted(part ? part->name.c_str() : asset.path.c_str());
                        ImGui::TextDisabled("%s",
                                            audio          ? "Drop on an Audio Player clip"
                                                : clip     ? "Drop on a compatible canvas"
                                                : place    ? "Drop in a viewport to place"
                                                : material ? "Drop on a mesh to apply a material copy"
                                                           : "Drop in a viewport to set the environment");
                        ImGui::EndDragDropSource();
                    }
                    if (ImGui::BeginPopupContextItem())
                    {
                        selected |= ImGui::IsWindowAppearing();
                        if (place && ImGui::MenuItem("Add to scene", nullptr, false, ready))
                            AddModel(asset, part ? part->id : String{});
                        if (script && ImGui::MenuItem("Open Script"))
                            openScript = true;
                        if (ImGui::MenuItem(revealLabel))
                            RevealSource(library->Source(asset), error);
                        if (ImGui::MenuItem("Reimport", nullptr, false, ready))
                            RequestAsset(library->Source(asset).c_str(), false);
                        ImGui::EndPopup();
                    }
                    if (selected)
                    {
                        selectedAsset = asset.id;
                        selectedPart = part ? part->id : String{};
                        pinnedView = -1;
                        Inspect(PropertiesTab::Asset);
                    }
                    if (openScript)
                        OpenScriptSource(asset);
                    if (part)
                        ImGui::Unindent();
                    ImGui::PopID();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(part ? partNames[size_t(part->type)] : sourceTypes[size_t(asset.type)]);
                    ImGui::TableNextColumn();
                    if (!part)
                        ImGui::TextUnformatted(library->Status(asset.id).c_str());
                    else if (part->type == PartType::Scene && part->index == asset.catalog->defaultScene)
                        ImGui::TextDisabled("Default");
                    else
                        ImGui::TextDisabled("%s", part->detail.substr(0, part->detail.find('\n')).c_str());
                }
            ImGui::EndTable();
        }
        ImGui::End();
    }

    void Workspace::OpenScriptSource(ProjectAsset const& asset)
    {
        auto path = library->Source(asset);
#if defined(_WIN32)
        auto native = std::filesystem::u8path(path.c_str());
        SHELLEXECUTEINFOW launch{};
        launch.cbSize = sizeof(launch);
        launch.fMask = SEE_MASK_FLAG_NO_UI;
        launch.lpFile = native.make_preferred().c_str();
        launch.nShow = SW_SHOWNORMAL;
        if (ShellExecuteExW(&launch))
            return;
        auto result = HRESULT_FROM_WIN32(GetLastError());
        if (result == HRESULT_FROM_WIN32(ERROR_NO_ASSOCIATION))
        {
            OPENASINFO options{native.c_str(), nullptr, OAIF_ALLOW_REGISTRATION | OAIF_EXEC};
            result = SHOpenWithDialog(nullptr, &options);
        }
        if (FAILED(result) && result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
            error = Format("Could not open {} (0x{:08X}).", path, uint32_t(result));
#else
        char const* args[]{openCommand, path.c_str(), nullptr};
        LaunchExternal(args, error);
#endif
    }

    void Workspace::DrawAssetProperties()
    {
        auto asset = library ? library->Find(selectedAsset) : std::nullopt;
        if (!asset)
        {
            ImGui::TextDisabled("Select a project asset.");
            return;
        }
        ImGui::TextWrapped("%s", asset->path.c_str());
        auto part = asset->catalog ? asset->catalog->Find(selectedPart) : nullptr;
        if (!selectedPart.empty() && !part)
        {
            ImGui::TextDisabled("This sub-asset is missing. Select another item in Assets.");
            return;
        }
        if (part)
        {
            ImGui::TextWrapped("%s / %s", partNames[size_t(part->type)], part->name.c_str());
            auto split = part->detail.find('\n');
            ImGui::TextWrapped("%s", part->detail.substr(0, split).c_str());
            if (split != String::npos && ImGui::TreeNode("Target hierarchy"))
            {
                ImGui::TextWrapped("%s", part->detail.c_str() + split + 1);
                ImGui::TreePop();
            }
            if (part->type == PartType::Mesh || part->type == PartType::Material)
            {
                bool mesh = part->type == PartType::Mesh;
                for (size_t i = 0; i < part->members.size(); ++i)
                {
                    size_t index = part->members[i];
                    auto const& parts = asset->catalog->parts;
                    auto* child = mesh ? nullptr : asset->catalog->At(PartType::Texture, index);
                    if (mesh && index < parts.size() && !parts[index].members.empty())
                        child = asset->catalog->At(PartType::Material, parts[index].members.front());
                    ImGui::PushID(int(i));
                    ImGui::Text("%s %zu", mesh ? "Slot" : "Texture", i + 1);
                    ImGui::SameLine();
                    if (child)
                    {
                        if (ImGui::SmallButton(child->name.c_str()))
                            selectedPart = child->id;
                    }
                    else
                        ImGui::TextDisabled("Default material");
                    ImGui::PopID();
                }
            }
            UI::Property("Local ID");
            ImGui::TextWrapped("%s", part->id.c_str());
        }
        UI::Property("Asset ID");
        ImGui::TextWrapped("%s", asset->id.c_str());
        UI::Property("Status");
        ImGui::TextUnformatted(library->Status(asset->id).c_str());
        ImGui::BeginDisabled(!DocumentReady() || !loads.empty());
        auto source = library->Source(*asset);
        if (asset->type == AssetType::Texture)
        {
            bool mips = asset->mipmaps;
            if (ImGui::Checkbox("Generate mipmaps", &mips) && library->SetMipmaps(*asset, mips, error))
                RequestAsset(source.c_str(), false);
            UI::Property("Desktop format");
            ImGui::TextUnformatted("BC7");
        }
        if (ImGui::Button("Reimport"))
            RequestAsset(source.c_str(), false);
        if (part && part->type == PartType::Clip && scene)
        {
            auto bind = [&](uint64_t root, uint64_t replace = 0)
            {
                auto load = ConstructUnique<AssetLoad>(GLOBAL_ALLOC, AssetLoad::Kind::ProjectImport, source.c_str());
                load->projectAsset = asset;
                load->modelPart = part->id;
                load->bindClip = true;
                load->targetID = root;
                load->relinkClip = replace;
                StartLoad(std::move(load));
            };
            auto selected = selection.PrimaryNode();
            if (scene->order.empty())
                ImGui::TextDisabled("Add a target hierarchy first.");
            else if (ImGui::BeginCombo("Bind to instance", "Choose target..."))
            {
                for (int i : scene->order)
                {
                    auto const& node = scene->nodes[i];
                    auto id = node.documentID;
                    if (node.instanceRoot ? node.instanceRoot != id : node.parent >= 0 && i != selected)
                        continue;
                    bool bound = std::ranges::any_of(
                        scene->clips, [&](auto const& c)
                        { return c.targetRoot == id && c.assetID == asset->id && c.part == part->id; });
                    auto label = Format("{} (#{}{})", node.name, id, bound ? ", bound" : "");
                    if (ImGui::Selectable(label.c_str(), i == selected, bound ? ImGuiSelectableFlags_Disabled : 0))
                        bind(id);
                }
                ImGui::EndCombo();
            }
            for (auto const& broken : scene->clips)
            {
                if (broken.issue.empty())
                    continue;
                auto id = broken.targetRoot;
                if (!std::ranges::any_of(scene->order, [&](int i) { return scene->nodes[i].documentID == id; }))
                {
                    if (selected < 0)
                        continue;
                    auto const& node = scene->nodes[selected];
                    id = node.instanceRoot ? node.instanceRoot : node.documentID;
                }
                auto label = Format("Relink {} on #{}###relink{}", broken.name, id, broken.documentID);
                if (ImGui::Button(label.c_str()))
                    bind(id, broken.documentID);
                ImGui::SetItemTooltip("%s", broken.issue.c_str());
            }
        }
        if (part && part->type == PartType::Material && scene)
        {
            const int node = selection.PrimaryNode();
            int ordinal = 0;
            for (auto const& slot : scene->instances)
            {
                if (slot.node != node)
                    continue;
                if (!ordinal)
                    ImGui::TextWrapped("Apply an editable copy to %s", scene->nodes[node].name.c_str());
                auto label = Format("Slot {} / {}", ++ordinal, scene->materialNames[slot.material]);
                if (ImGui::Button(label.c_str()))
                    CopyMaterial(*asset, part->id, slot.documentID);
            }
            if (!ordinal)
                ImGui::TextDisabled("Select a mesh in Hierarchy to assign a material copy.");
        }
        if (asset->type == AssetType::Script)
        {
            ImGui::SameLine();
            if (ImGui::Button("Open Script"))
                OpenScriptSource(*asset);
        }
        else if (Placeable(*asset, part))
        {
            ImGui::SameLine();
            if (ImGui::Button("Add to scene"))
                AddModel(*asset, selectedPart);
        }
        else if (asset->type == AssetType::Environment)
        {
            ImGui::SameLine();
            if (ImGui::Button("Use environment"))
                Open(source.c_str(), environmentPathEvent);
        }
        ImGui::EndDisabled();
    }
} // namespace Editor
