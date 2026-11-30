#pragma once
#include <RHIVulkan/Application.hpp>
#include <RenderCore/Presenter.hpp>
#include <SDL3/SDL.h>
#include "View.hpp"
namespace Editor
{
    enum class PropertiesTab
    {
        Render,
        Camera,
        Object,
        Animation
    };
    struct Workspace
    {
        SDL_Window* window{};
        UniquePtr<VulkanApplication> app;
        RHIApplicationScopedHandle<RHIDevice> device;
        UniquePtr<JobSystem> jobs;
        RHIDeviceScopedHandle<RHISurface> surface;
        RHIDeviceScopedHandle<RHISwapchain> swapchain;
        UniquePtr<Presenter> presenter;
        UniquePtr<Renderer> composite, prepare;
        GraphSequence sequence;
        UniquePtr<Scene> scene;
        static constexpr int poseView = 2;
        Array<CameraView, poseView + 1> views;
        int renderFocus{1};
        bool settleHistory{};
        int focused{}, selected{-1}, track{-1}, strip{-1}, clip{};
        float playhead{}, clipTime{};
        bool split{true}, animation{}, solo{}, playing{}, loop{true}, dirty{true}, running{true}, resize{};
        bool gizmos{true}, bones{true}, palette{};
        int operation{}, selectedPass{-1};
        bool resetLayout{}, showGrid{true};
        int graphTab{};
        PropertiesTab propertiesTab{PropertiesTab::Render};
        int pinnedView{-1};
        bool inspectorAnimation{}, appendFile{};
        Array<char, 96> propertySearch{};
        ImVec2 relativeMotion{};
        ImGuiStyle baseStyle;
        float uiScale{};
        String error, openPath;
        Vector<int> hierarchyAncestors{GLOBAL_ALLOC};
        void Initialize();
        void Swapchain();
        void Replace(UniquePtr<Scene> next, bool append = false);
        void Open(char const* path, bool append = false);
        void AddNode(uint32_t lightType);
        void Frame(float dt);
        void Draw();
        void Focus(int index);
        void DrawStatus();
        void DrawViewport(int index);
        void DrawHierarchy();
        void DrawInspector();
        void Inspect(PropertiesTab tab);
        void DrawGraph();
        void DrawTimeline();
        void DrawPalette();
        void FrameSelected();
        void Shutdown();
    };
} // namespace Editor
