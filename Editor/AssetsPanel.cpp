#include <imgui_internal.h>
#include "Style.hpp"
#include "Workspace.hpp"
#if defined(_WIN32)
#include <windows.h>

#include <shellapi.h>
#endif

namespace Editor
{
    bool Workspace::CreateProject(String const& folder)
    {
        if (!DocumentReady() || documentPath.empty() || library)
            return false;
        auto project = ProjectLibrary::Open(documentPath.c_str(), folder, true, error);
        if (!project)
            return false;
        FinishEdit();
        auto attachments = scene->components;
        if (!project->ImportEmbeddedScripts(attachments, error))
            return false;
        auto snapshot = history.Current();
        SceneData staged;
        staged.components = attachments;
        uint64_t next = 1;
        CaptureDocument(staged, next, snapshot, Fields(Section::Components));
        if (!SaveDocumentFile(documentPath.c_str(), snapshot, error, folder))
            return false;
        scene->components = std::move(attachments);
        history.Commit(*scene, "Link project scripts", Fields(Section::Components));
        scene->assetFolder = folder;
        library = std::move(project);
        history.MarkSaved();
        UpdateDocumentTitle();
        return true;
    }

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

    void Workspace::DrawAssets()
    {
        if (auto* analysis = ImGui::FindWindowByName("Render graph###Analysis"); analysis && analysis->DockId)
            ImGui::SetNextWindowDockID(analysis->DockId, ImGuiCond_FirstUseEver);
        if (!UI::BeginPanel("Assets"))
        {
            ImGui::End();
            return;
        }
        const bool ready = DocumentReady() && loads.empty();
        bool refilter = false;
        if (ImGui::BeginMenuBar())
        {
            ImGui::SetNextItemWidth(UI::Pixels(180));
            refilter = ImGui::InputTextWithHint("##assets", "Search assets", assetSearch.data(), assetSearch.size());
            ImGui::BeginDisabled(!ready || !library);
            if (ImGui::Button("Import..."))
            {
                static constexpr SDL_DialogFileFilter filter{"Project assets", "gltf;glb;png;jpg;jpeg;tga;bmp;hdr;lua"};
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
            if (ImGui::Button("Refresh"))
                library->Scan(error);
            ImGui::EndDisabled();
            ImGui::EndMenuBar();
        }
        if (!library)
        {
            ImGui::BeginDisabled(!ready);
            if (documentPath.empty())
            {
                ImGui::TextUnformatted("Save this scene to choose its project folder.");
                if (ImGui::Button("Save document..."))
                    Execute(DocumentCommand::SaveAs);
            }
            else
            {
                ImGui::SetNextItemWidth(UI::Pixels(200));
                ImGui::InputText("Source folder", assetFolderInput.data(), assetFolderInput.size());
                if (ImGui::Button("Create asset library"))
                    CreateProject(assetFolderInput.data());
            }
            ImGui::EndDisabled();
        }
        else if (ImGui::BeginTable("Project assets", 3,
                                   ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY))
        {
            ImGui::TableSetupColumn("Source", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, UI::Pixels(90));
            ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, UI::Pixels(120));
            ImGui::TableHeadersRow();
            auto assets = library->Entries();
            if (refilter || assets != shownAssets)
            {
                filteredAssets.clear();
                for (size_t i = 0; i < assets->size(); ++i)
                    if (!assetSearch[0] || ImStristr((*assets)[i].path.c_str(), nullptr, assetSearch.data(), nullptr))
                        filteredAssets.push_back(i);
                shownAssets = assets;
            }
            ImGuiListClipper clipper;
            clipper.Begin(int(filteredAssets.size()));
            while (clipper.Step())
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                {
                    auto const& asset = (*assets)[filteredAssets[i]];
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    if (ImGui::Selectable(asset.path.c_str(), selectedAsset == asset.id,
                                          ImGuiSelectableFlags_SpanAllColumns))
                    {
                        selectedAsset = asset.id;
                        pinnedView = -1;
                        Inspect(PropertiesTab::Asset);
                    }
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(asset.type == AssetType::Model         ? "Model"
                                               : asset.type == AssetType::Texture ? "Texture"
                                               : asset.type == AssetType::Script  ? "Lua script"
                                                                                  : "Environment");
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(library->Status(asset.id).c_str());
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
        // Use the registered edit association. The open verb for .lua may run an interpreter.
        if (reinterpret_cast<INT_PTR>(
                ShellExecuteW(nullptr, L"edit", native.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32)
            return;
        char const* args[]{"notepad.exe", path.c_str(), nullptr};
#elif defined(__APPLE__)
        char const* args[]{"open", "-t", path.c_str(), nullptr};
#else
        char const* args[]{"xdg-open", path.c_str(), nullptr};
#endif
        if (auto* process = SDL_CreateProcess(args, false))
            SDL_DestroyProcess(process);
        else
            error = SDL_GetError();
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
        if (asset->type == AssetType::Script)
        {
            ImGui::SameLine();
            if (ImGui::Button("Open Script"))
                OpenScriptSource(*asset);
        }
        else if (asset->type != AssetType::Texture)
        {
            ImGui::SameLine();
            if (ImGui::Button(asset->type == AssetType::Model ? "Add to scene" : "Use environment"))
                Open(source.c_str(), asset->type == AssetType::Model ? appendSceneEvent : environmentPathEvent);
        }
        ImGui::EndDisabled();
    }
} // namespace Editor
