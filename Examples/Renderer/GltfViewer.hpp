#pragma once
#include "Examples.hpp"
#include <Editor/DisplayOptions.hpp>
#include <Editor/Tables/Matcaps.hpp>
#include <Editor/Tables/ViewLUTs.hpp>
#include <Renderer/Rasterizer/GTAO.hpp>
#include <Renderer/Rasterizer/TAA.hpp>

// Own all parameters referenced by render passes for the lifetime of the graph.
struct GltfViewer
{
    RendererKind pipeline{RendererKind::Raster};
    Editor::Display display{}, engineOutputs[3]{};
    RendererConfig config{};
    RendererUBO ubo{};
    bool visible{true}, rebuild{true}, reset{};
    bool sceneLights{}, updateLights{};
    uint32_t sceneLightCount{};
    float skyStrength{1}, sunStrength{3};
    float3 sunDirection{1, -2, -1};
    StringView lastLightingPreset{};
    uint32_t projection{};
    int scale{100}, pendingScale{100};
    uint32_t debugQueues{kAllRasterQueues}, visibilityQueues{RasterQueueBit(RasterQueue::Opaque)};
    uint32_t directChannel{};
    bool encodeDebugSrgb{true}, grid{};
    float4 gridColor{.5f, .5f, .5f, .4f};
    int matcap{kDefaultMatcap}, lut{kDefaultViewLUTSdr};
    TextureHandle matcaps[std::size(kMatcaps)], luts[std::size(kViewLUTsSdr)];
    float matcapBrightness{1};
    bool enableGTAO{true}, enableTAA{}, enableFSR{}, builtFSR{};
    GTAOConfig gtao{};
    TAAConfig taa{};
    uint32_t sampleLimit{}, samplesPerFrame{1};
    bool paused{}, tracePaused{};
    uint64_t lastTraceFrame{};
    bool enableBloom{}, enableMotionBlur{}, depthOfField{}, bypassPost{};
    Postprocess::MotionBlurConfig motionBlur{};
    Postprocess::BloomConfig bloom{};
    float aperture{.01f};
    float blasLODError{};
    uint64_t blasLODRevision{};
    float temperature{6500}, tint{};
    Postprocess::UberSettings look{};
    mat3 channelMixer{1};
    String textureError;

    const char* EngineName() const { return Editor::pipelineNames[int(pipeline)]; }
    bool Draw(FExampleOrbitCamera& camera, RHIDeviceCapabilities const& caps, GPUScene& gpu);
    void Build(Renderer* r, GPUScene& gpu);
    void Update(Renderer* r, GPUScene& gpu, FExampleOrbitCamera const& camera);
    void FrameSubmitted();

    void Preview(bool probes);
    void RasterSettings(bool rayQueries, bool probes);
    void PathTracing(RHIDeviceCapabilities const& caps);
    void Lighting(bool rayQueries, bool hasProbes);
    void Materials(GPUScene& gpu);
    void Camera(FExampleOrbitCamera& camera);
};
