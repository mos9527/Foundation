// Minimal Dear ImGui integration sample using the Foundation backend.
// Opens the standard ImGui demo window over a rendered frame.
#include "Examples.hpp"
#include <Bindings/ImGui.hpp>
#include <RenderCore/ImmediateContext.hpp>
#include <RenderUtils/CSDebugText.hpp>
using namespace RenderUtils;

static void CheckImageLifetime(SDL_Window* window, ExampleVulkanContext& ctx)
{
    const uint32_t pixel = 0xffffffff;
    const RHITextureDesc desc{.usage = RHITextureUsageBits::SampledImage | RHITextureUsageBits::TransferDestination,
                              .extent = {1, 1, 1}, .format = RHIResourceFormat::R8G8B8A8Unorm};
    auto image = ImmediateCreateTexture(ctx.device.Get(), desc, &pixel, sizeof(pixel), RHITextureLayout::ShaderReadOnly);
    const RHITextureViewDesc viewDesc{.format = desc.format, .range = RHITextureSubresourceRange::Create()};
    auto view = image->CreateTextureView(viewDesc);
    WeakPtr<void> backing = view->RetainForSampling();
    const auto id = ImGui_ImplFoundation_AddImage(view.Get());
    ImGui_ImplFoundation_NewFrame();
    ImGui::NewFrame();
    ImGui::GetForegroundDrawList()->AddImage(id, {0, 0}, {32, 32});
    ImGui_ImplFoundation_RemoveImage(id);
    view.Reset();
    image.Reset();
    CHECK_MSG(!backing.expired(), "Queued draw lost its sampled image");
    Examples_NewFrame(window, ctx);

    // Replay the stale ID across fence-slot reuse. It must neither extend the original
    // lifetime nor resolve to a new registration that reuses the descriptor.
    for (uint32_t i = 0; i <= ctx.renderer->GetFrameSwaps(); ++i)
    {
        ImGui_ImplFoundation_NewFrame();
        ImGui::NewFrame();
        if (i == 0)
            CHECK_MSG(!backing.expired(), "Submitted draw lost its image before fence-slot reuse");
        ImGui::GetForegroundDrawList()->AddImage(id, {0, 0}, {32, 32});
        Examples_NewFrame(window, ctx);
    }
    CHECK_MSG(backing.expired(), "Removed UI image survived fence-slot reuse");
    auto replacement = ImmediateCreateTexture(ctx.device.Get(), desc, &pixel, sizeof(pixel), RHITextureLayout::ShaderReadOnly);
    auto replacementView = replacement->CreateTextureView(viewDesc);
    auto replacementID = ImGui_ImplFoundation_AddImage(replacementView.Get());
    CHECK_MSG(id != replacementID, "Recycled descriptor reused an old UI ID");
    ImGui_ImplFoundation_NewFrame();
    ImGui::NewFrame();
    ImGui::GetForegroundDrawList()->AddImage(id, {0, 0}, {32, 32});
    ImGui::GetForegroundDrawList()->AddImage(replacementID, {32, 0}, {64, 32});
    Examples_NewFrame(window, ctx);
    ImGui_ImplFoundation_RemoveImage(replacementID);
}

int main(int argc, char** argv)
{
    const bool checkImages = std::find(argv + 1, argv + argc, std::string_view("--check-image-lifetime")) != argv + argc;
    SDL_Window* window =
        SDL_CreateWindow(FOUNDATION_APPLICATION_TITLE("ImGui Example"), 800, 600,
                         Examples_SDLWindowFlagsVulkan | (checkImages ? SDL_WINDOW_HIDDEN : 0));
    auto ctx = Examples_InitVulkan(window, argc, argv, {
        .threadCount = 0 /* ST recording */
    });
    CSDebugTextData lines[5]{};
    lines[0].x = lines[0].y = 16, lines[0].SetText("ImGui Demo Window");
    ImGui_ImplFoundation_SetupContextWithDefaultStyles();
    ImGui_ImplFoundation_Init(ctx.device.Get(), window);
    ctx.renderer->BeginSetup();
    ImGui_ImplFoundation_CreatePass(ctx.renderer.get(), "ImGui Pass", true /* clear */, FSetupDefault{});
    createCSDebugTextPassBackBuffer(ctx.renderer.get(), "Debug Text", lines);
    ctx.renderer->EndSetup();
    ExampleInputState input;
    ExampleFpsCounter fps;
    if (checkImages)
        CheckImageLifetime(window, ctx);
    while (!checkImages)
    {
        Examples_BeginFrameInput(input);
        if (Examples_PollEvents(window, ctx, input, nullptr, ImGui_ImplFoundation_ProcessEvent))
            break;
        lines[1].x = 16, lines[1].y = 40, lines[1].SetText(Format("FPS: {}", fps.Update()));
        ImGui_ImplFoundation_NewFrame();
        ImGui::NewFrame();
        ImGui::ShowDemoWindow();
        Examples_NewFrame(window, ctx);
    }
    ImGui_ImplFoundation_Shutdown();
    Examples_DestroyVulkan(window, ctx);

    return 0;
}
