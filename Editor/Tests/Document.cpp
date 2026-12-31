#include "../CameraSettings.hpp"
#include "../Document.hpp"
#include "../HierarchySelection.hpp"
#include "../ProjectLibrary.hpp"
#include "../Shaders/CameraProjection.h"
#include <SDL3/SDL.h>
#include <cstdio>

using namespace Editor;

namespace
{
    SceneData Fixture()
    {
        SceneData s;
        s.nodes.push_back({.name = "Animated parent"});
        s.nodes.push_back({.name = "Key", .parent = 0});
        s.order = {0, 1};
        s.lights.push_back({1, {.flags = kGSLightTypePoint, .color = {1, 1, 1}, .power = 20}});
        s.cameras.push_back({.node = 0, .fov = 50, .nearClip = .1f, .projection = 4, .orthoHalfSize = {2, 2}});
        s.clips.emplace_back().channels.emplace_back();
        auto& ch = s.clips[0].channels[0];
        ch.node = 0;
        auto chKeys = ConstructShared<ChannelKeys>(GLOBAL_ALLOC);
        chKeys->times = {0, 1};
        chKeys->values = {float4(0), float4(1)};
        ch.keys = chKeys;
        s.tracks.emplace_back().strips.push_back({.clip = 0, .end = 1, .clipEnd = 1});
        auto cpu = ConstructShared<Asset::Mesh>(GLOBAL_ALLOC);
        cpu->vertices.resize(3);
        cpu->vertices[1].position.x = 1;
        cpu->vertices[2].position.y = 1;
        cpu->indices = {0, 1, 2};
        s.meshes.push_back({.source = cpu, .node = 0});
        s.materials.emplace_back();
        s.materialNames.emplace_back("Clay");
        auto image = ConstructShared<FTexture>(GLOBAL_ALLOC, GLOBAL_ALLOC);
        image->Initialize(RHIResourceFormat::R8Unorm, RHITextureDimension::E2D, 2, 2, 1);
        image->bytes = {0, 63, 127, 255};
        s.textures.push_back({.image = image, .name = "Mask"});
        s.textures.push_back({.image = image, .name = "Mask alias"});
        s.materials[0].baseColorTexture = 1;
        s.instances.push_back({.node = 0, .motionID = 1});
        return s;
    }

    void CheckCameraProjections()
    {
        constexpr float aspect = 16.f / 9.f;
        const auto camera = infinitePerspectiveRHReverseZ(radians(60.f), aspect, .1f);
        const float2 jitter{.001f, -.002f};
        for (auto kind : {RendererKind::Raster, RendererKind::Realtime})
        {
            RendererUBO ubo{};
            for (auto lens : {CameraProjection::Panini, CameraProjection::Fisheye, CameraProjection::FisheyeEquisolid})
            {
                const uint32_t id = to_integer(lens);
                UpdateRendererCameraUBO(ubo, ubo.frameNumber + 1, mat4(1.f), camera, jitter, kind, id);
                CHECK(ubo.cameraProjection == to_integer(CameraProjection::Perspective) && ubo.displayProjection == id);
                CHECK(std::abs(ubo.displayTanHalfFov.y - std::tan(radians(30.f))) < 1e-6f);
                const float expected = lens == CameraProjection::Panini ? 60.f :
                                       lens == CameraProjection::Fisheye ? 83.433f : 89.614f;
                CHECK(std::abs(degrees(2.f * std::atan(ubo.cameraTanHalfFov.y)) - expected) < .002f);
                auto source = infinitePerspectiveRHReverseZ(2.f * std::atan(ubo.cameraTanHalfFov.y), aspect, .1f);
                CHECK(length(ubo.projPlanes - planeSymmetric(source)) < 1e-5f);
                // Trace through the authored lens, then project into the fitted, jittered render target.
                for (float2 ndc : {float2(0), float2(.45f, -.8f), float2(-1, 1), float2(1, -1)})
                {
                    float3 ray = LensViewDirection(ndc, aspect, ubo.displayTanHalfFov, id);
                    CHECK(length(ProjectLensDirection(ray, id, ubo.displayTanHalfFov, aspect) - ndc) < 1e-5f);
                    float4 q = ubo.proj * float4(ray, 1);
                    float2 uv = float2(q) / q.w - jitter;
                    CHECK(q.w > 0 && std::max(std::abs(uv.x), std::abs(uv.y)) <= 1.00001f);
                    CHECK(length(uv - float2(ray) / (-ray.z * ubo.cameraTanHalfFov)) < 1e-5f);
                    if (std::abs(ndc.x) == 1.f)
                        CHECK(length(uv - ndc) < 1e-5f);
                }
            }
            const auto previous = ubo.proj;
            auto wide = infinitePerspectiveRHReverseZ(radians(100.f), aspect, .1f);
            UpdateRendererCameraUBO(ubo, 4, mat4(1.f), wide, {}, kind, to_integer(CameraProjection::Fisheye));
            CHECK(ubo.previousViewProj == previous && ubo.previousRasterJitterNDC == jitter);
            CHECK(ubo.cameraTanHalfFov.y > 0 && std::isfinite(ubo.cameraTanHalfFov.y));
            CHECK(LensViewDirection(float2(1, 1), aspect, ubo.displayTanHalfFov, ubo.displayProjection).z > 0);
            UpdateRendererCameraUBO(ubo, 5, mat4(1.f), camera, {}, kind, to_integer(CameraProjection::Panoramic));
            CHECK(ubo.displayProjection == to_integer(CameraProjection::Perspective) && ubo.proj == camera);
            auto ortho = glm::orthoRH_ZO(-2.f, 2.f, -1.f, 1.f, 100.f, .1f);
            UpdateRendererCameraUBO(ubo, 6, mat4(1.f), ortho, {}, kind, to_integer(CameraProjection::Orthographic));
            CHECK(ubo.proj == ortho && ubo.displayProjection == ubo.cameraProjection &&
                  ubo.cameraTanHalfFov == float2(2, 1));
        }
        RendererUBO native{};
        UpdateRendererCameraUBO(native, 1, mat4(1.f), camera, {}, RendererKind::Progressive,
                                to_integer(CameraProjection::Fisheye));
        CHECK(native.proj == camera && native.cameraProjection == to_integer(CameraProjection::Fisheye) &&
              native.displayProjection == native.cameraProjection && native.displayTanHalfFov == native.cameraTanHalfFov);
    }

    void CheckSceneCameraProjection(const char* folder)
    {
        SceneData scene;
        scene.nodes.push_back({.name = "Camera"});
        scene.order.push_back(0);
        const float fov = radians(41.5f);
        scene.cameras.push_back({.node = 0, .fov = fov, .nearClip = .1f, .lens = {.focus = 4.f}});
        DocumentHistory history;
        history.Reset(scene);
        const int fish = int(CameraProjection::FisheyeEquisolid);
        CHECK(SetSceneCameraProjection(scene.cameras[0], fish));
        CHECK(!SetSceneCameraProjection(scene.cameras[0], fish));
        CHECK(history.Commit(scene, "Edit Camera", Fields(Section::Cameras)));
        CHECK(ApplyPropertyEdit(scene, *history.Step(false), false));
        history.Accept(false);
        CHECK(scene.cameras[0].projection == int(CameraProjection::Perspective));
        CHECK(ApplyPropertyEdit(scene, *history.Step(true), true));
        history.Accept(true);
        CHECK(scene.cameras[0].projection == fish && scene.cameras[0].fov == fov);

        auto path = Format("{}/projection-{}.fndoc", folder, SDL_GetTicksNS());
        String error;
        CHECK_MSG(SaveDocumentFile(path.c_str(), history.Current(), error), "{}", error);
        SceneData reopened;
        CHECK_MSG(LoadDocumentFile(path.c_str(), reopened, error), "{}", error);
        CHECK(SDL_RemovePath(path.c_str()));
        auto& camera = reopened.cameras.at(0);
        CHECK(camera.projection == fish && camera.fov == fov && camera.lens.focus == 4.f);
        CHECK(SetSceneCameraProjection(camera, int(CameraProjection::Orthographic)));
        CHECK(std::abs(camera.orthoHalfSize.y - 4.f * std::tan(.5f * fov)) < 1e-5f && camera.farClip > camera.nearClip);
        camera.orthoHalfSize = {3, 2};
        camera.farClip = 500;
        CHECK(SetSceneCameraProjection(camera, int(CameraProjection::Panini)));
        CHECK(SetSceneCameraProjection(camera, int(CameraProjection::Orthographic)));
        CHECK(camera.orthoHalfSize == float2(3, 2) && camera.farClip == 500 && camera.fov == fov);
    }

    void CheckRenderSettings(const char* folder)
    {
        auto path = Format("{}/render-{}.fndoc", folder, SDL_GetTicksNS());
        String error;
        SceneData scene;
        auto read = [&](const char* json)
        {
            CHECK(SDL_SaveFile(path.c_str(), json, std::strlen(json)));
            return LoadDocumentFile(path.c_str(), scene, error);
        };
        CHECK(read(R"({"format":"Foundation Scene","version":1,"nodes":[{"id":1}],"cameras":[{"id":2,"node":0,"projection":5}]})"));
        CHECK(scene.cameras.size() == 1 && scene.cameras[0].projection == int(CameraProjection::FisheyeEquisolid));
        // With a 90 degree vertical FOV, a horizontal ray at 60 degrees has
        // radius sin(30)/sin(22.5) in half-heights for the equisolid lens.
        float3 ray = normalize(float3(std::sqrt(3.f), 0, -1));
        auto project = [&](CameraProjection lens)
        {
            return ProjectLensDirection(ray, uint32_t(lens), float2(2, 1), 2.f);
        };
        CHECK(length(project(CameraProjection::FisheyeEquisolid) - float2(.65328148f, 0)) < 1e-5f);
        CHECK(length(project(CameraProjection::Fisheye) - float2(2.f / 3.f, 0)) < 1e-5f);
        CHECK(read(R"({"format":"Foundation Scene","version":1,"settings":{"sdrViewLUT":5}})"));
        CHECK(scene.renderSettings.Empty() && scene.sdrViewLUT == 5);
        CameraSettings view;
        GPUScene::TextureStreamingSettings streaming;
        view.InheritSceneView(scene);
        CHECK(view.sdrViewLUT == 5);
        const RHIExtent2D base{1281, 721};
        const auto native = view.Resolution(base, true, false);
        CHECK(native.render == base && native.display == base);
        const auto narrow = view.Resolution({8, 720}, true, false);
        CHECK(narrow.render == RHIExtent2D(16, 720) && narrow.display == narrow.render);
        CHECK(read(R"({"format":"Foundation Scene","version":1,"render":{"resolutionPercent":250}})"));
        scene.renderSettings.Apply(view, streaming);
        CHECK(view.resolutionPercent == 200 && view.pendingScale == 200);
        for (bool fsr : {false, true})
        {
            const auto full = view.Resolution(base, fsr, false);
            CHECK(full.render == base * 2u && full.display == base);
        }
        view.resolutionPercent = 150;
        const auto still = view.Resolution(base, false, true);
        CHECK(still.render == RHIExtent2D(1921, 1081) && still.display == base);
        CHECK(read(R"({"format":"Foundation Scene","version":1,"render":{"resolutionPercent":10}})"));
        scene.renderSettings.Apply(view, streaming);
        CHECK(view.resolutionPercent == 25 && view.pendingScale == 25);
        view.resolutionPercent = 50;
        const auto preview = view.Resolution(base, false, false);
        const auto upscale = view.Resolution(base, true, false);
        CHECK(preview.render == RHIExtent2D(640, 360) && preview.display == preview.render);
        CHECK(upscale.render == preview.render && upscale.display == base);
        CHECK(view.Resolution(base, false, true).render == base);
        CHECK(read(R"({"format":"Foundation Scene","version":1,"settings":{"sdrViewLUT":5},
            "render":{"postprocess":{"sdrViewLUT":0}}})"));
        scene.renderSettings.Apply(view, streaming);
        CHECK(view.sdrViewLUT == 0);
        CHECK(view.config.rasterDenoiser == RasterDenoiser::Auto);
        CHECK(view.config.rasterRelaxIterations == 2 && view.config.froxel.historyMissSamples == 2);
        CHECK(view.config.froxel.rasterLights == RasterFogLights::SampleOneLocal);
        CHECK(view.config.EffectiveRasterDenoiser(false, true) == RasterDenoiser::DIRECT);
        CHECK(view.config.EffectiveRasterDenoiser(true, true) == RasterDenoiser::RELAX);
        CHECK(view.config.EffectiveRasterDenoiser(false, false) == RasterDenoiser::DIRECT);
        CHECK(view.config.EffectiveRasterDenoiser(true, false) == RasterDenoiser::Raw);
        RendererConfig lighting{.viewFlags = ViewFlagsBits::EnableRasterRTScreenIndirect};
        CHECK(lighting.UsesRasterIndirect() && !lighting.UsesRasterIndirect(true));
        lighting.viewFlags |= ViewFlagsBits::RasterLightmap;
        CHECK(!lighting.UsesRasterIndirect());
        CHECK(read(R"({"format":"Foundation Scene","version":1,"render":{"raster":{"rasterDenoise":true,"rasterNativeDirect":false}}})"));
        scene.renderSettings.Apply(view, streaming);
        CHECK(view.config.rasterDenoiser == RasterDenoiser::Auto);
        CHECK(read(R"({"format":"Foundation Scene","version":1,"render":{"raster":{"rasterDenoise":false}}})"));
        scene.renderSettings.Apply(view, streaming);
        CHECK(view.config.rasterDenoiser == RasterDenoiser::Raw);
        CHECK(read(R"({"format":"Foundation Scene","version":1,"render":{"raster":{"rasterNativeDirect":true}}})"));
        scene.renderSettings.Apply(view, streaming);
        CHECK(view.config.rasterDenoiser == RasterDenoiser::DIRECT);
        CHECK(!read(R"({"format":"Foundation Scene","version":1,"render":{"raster":{"rasterDenoiser":42}}})"));
        CHECK(read(R"({"format":"Foundation Scene","version":1,"render":{"raster":{"rasterRelaxIterations":99}}})"));
        scene.renderSettings.Apply(view, streaming);
        CHECK(view.config.rasterRelaxIterations == 8);
        CHECK(read(R"({"format":"Foundation Scene","version":1,"render":{"raster":{"rasterLocalLightPeriod":0}}})"));
        scene.renderSettings.Apply(view, streaming);
        CHECK(view.config.rasterLocalLightSamples == 0 && view.config.rasterDenoiser == RasterDenoiser::Auto);
        CHECK(read(R"({"format":"Foundation Scene","version":1,"render":{"raster":{"rasterLocalLightPeriod":4}}})"));
        scene.renderSettings.Apply(view, streaming);
        CHECK(view.config.rasterLocalLightSamples == 1);
        CHECK(!read(R"({"format":"Foundation Scene","version":1,"render":{"raster":{"rasterLocalLightSamples":3}}})"));
        CHECK(read(R"({"format":"Foundation Scene","version":1,"render":{"froxel":{
            "range":12,"startDistance":42,"historyWeight":1.5,"historyMissSamples":0,"rasterLights":99,
            "depthDistributionScale":0,"budgetMiB":1,"slices":0}}})"));
        scene.renderSettings.Apply(view, streaming);
        CHECK(view.config.froxel.startDistance == FroxelSettings::MaxStart(12) &&
              view.config.froxel.historyWeight == .98f && view.config.froxel.historyMissSamples == 1);
        CHECK(view.config.froxel.depthDistributionScale == 1 && view.config.froxel.budgetMiB == 16 &&
              view.config.froxel.slices == 1);
        CHECK(view.config.froxel.rasterLights == RasterFogLights::SampleOneLocal);
        CHECK(read(R"({"format":"Foundation Scene","version":1,"render":{"froxel":{"rasterLights":0}}})"));
        scene.renderSettings.Apply(view, streaming);
        CHECK(view.config.froxel.rasterLights == RasterFogLights::All);
        FroxelSettings fog;
        CHECK(fog.EffectiveRasterLights() == RasterFogLights::SampleOneLocal);
        fog.temporal = false;
        CHECK(fog.EffectiveRasterLights() == RasterFogLights::All);
        fog.temporal = true;
        fog.historyWeight = 0;
        CHECK(fog.EffectiveRasterLights() == RasterFogLights::All);
        fog.rasterLights = RasterFogLights::SunOnly;
        CHECK(fog.EffectiveRasterLights() == RasterFogLights::SunOnly);
        CHECK(read(R"({"format":"Foundation Scene","version":1,"settings":{"sdrViewLUT":1},
            "render":{"renderer":"rtpt","resolutionPreset":99,"raster":{"taa":{"sampleCount":0}},
                      "postprocess":{"hdrViewLUT":-1,"bloom":{"enableBloom":true}}}})"));
        scene.renderSettings.Apply(view, streaming);
        CHECK(view.pipeline == Pipeline::Realtime && view.resolutionPreset == 0 && view.taa.sampleCount == 2);
        CHECK(view.config.froxel.enabled && view.config.transparency == RasterTransparency::ForwardReference);
        CHECK(view.config.froxel.temporal && view.config.froxel.cubic && view.config.froxel.startDistance == 0 &&
              view.config.froxel.historyWeight == .9f && view.config.froxel.historyMissSamples == 2);
        CHECK(view.config.froxel.depthCull && view.config.froxel.depthDistributionScale == 32 &&
              view.config.froxel.budgetMiB == 384);
        CHECK(view.enableBloom && view.sdrViewLUT == 1 && view.hdrViewLUT == kDefaultViewLUTHdr);
        CHECK(!read(R"({"format":"Foundation Scene","version":1,"render":{"renderer":"bad"}})"));
        CHECK(!read(R"({"format":"Foundation Scene","version":1,"render":{"rtpt":{"ptLightingSampling":10}}})"));
        CHECK(!read(R"({"format":"Foundation Scene","version":1,"render":{"postprocess":[]}})"));
        CHECK(!read(R"({"format":"Foundation Scene","version":1,"render":{"postprocess":{"focusBias":1e80}}})"));

        auto baseline = scene.renderSettings;
        for (bool rayQueries : {false, true})
        {
            baseline.Apply(view, streaming, rayQueries, Pipeline::Progressive);
            CHECK(view.pipeline == (rayQueries ? Pipeline::Progressive : Pipeline::Raster));
            RenderSettings saved;
            saved.Capture(view, streaming);
            CHECK(saved == baseline);
        }
        baseline.Apply(view, streaming);
        DocumentHistory history;
        history.Reset(scene);
        view.resolutionPreset = 2;
        view.resolutionPercent = 73;
        view.ubo.ptSamplesPerPixel = 7;
        view.ubo.ptMaxBounces = 24;
        view.ubo.ptFireflyClamp = 3.25f;
        view.config.ptSampler = PTSampler::PCG;
        CHECK(view.config.rasterLightSampler == LightSampler::BVH && !view.config.rasterNEEAT && view.config.ptNEEAT);
        CHECK(view.ubo.neeATHistoryShare == .5f && view.ubo.neeATMinSamples == 2 &&
              view.ubo.neeATWeightExponent == .5f && view.ubo.neeATJitter == 1 &&
              view.ubo.neeATTopUp == 1 && view.ubo.neeATDenseFeedback == 1 &&
              view.ubo.neeATIndependentRNG == 0 && view.ubo.neeATCandidates == 1);
        view.config.rasterLightSampler = LightSampler::Uniform;
        view.config.rasterNEEAT = true;
        view.config.ptNEEAT = false;
        view.ubo.neeATHistoryShare = .75f;
        view.ubo.neeATMinSamples = 3;
        view.ubo.neeATWeightExponent = 1.f;
        view.ubo.neeATJitter = 0;
        view.ubo.neeATTopUp = view.ubo.neeATDenseFeedback = 0;
        view.ubo.neeATIndependentRNG = 1;
        view.ubo.neeATCandidates = 4;
        view.config.ptSharc = false;
        view.config.ptLightingSampling = PTLightingSampling::Quarter;
        view.config.ptDenoiseDiffuseHistory = 43;
        view.blasLODError = .0125f;
        view.config.rasterGIScalePercent = 71;
        view.config.rasterShadowScalePercent = 25;
        view.config.fogRenderScalePercent = 33;
        view.config.froxel.enabled = false;
        view.config.froxel.probeLighting = false;
        view.config.froxel.rasterLights = RasterFogLights::SunOnly;
        view.config.froxel.lighting = 2;
        view.config.froxel.slices = 320;
        view.config.froxel.budgetMiB = 160;
        view.config.froxel.depthDistributionScale = 43.5f;
        view.config.froxel.depthCull = false;
        view.config.froxel.startDistance = 7.5f;
        view.config.froxel.temporal = view.config.froxel.cubic = false;
        view.config.froxel.historyWeight = .82f;
        view.config.froxel.historyMissSamples = 4;
        view.config.transparency = RasterTransparency::AVBOIT;
        view.config.oitAdaptive = false;
        view.config.oitGridShading = true;
        view.config.oitSlices = 91;
        view.config.viewFlags = ViewFlagsBits::EnableRasterRTShadows | ViewFlagsBits::ForceRasterHardShadows |
                                ViewFlagsBits::RasterSunOnlyShadows;
        CHECK(view.config.rasterLocalLightSamples == 2 && view.config.rasterLightSTBN);
        view.config.rasterLocalLightSamples = 4;
        view.config.rasterLightSTBN = false;
        view.config.frontLayer = RasterFrontLayer::Full;
        view.config.backLayer = RasterBackLayer::IndirectOnly;
        CHECK(!view.config.transmissionShadows);
        view.config.transmissionShadows = true;
        view.config.rasterShadowCasters = RasterShadowCasters::CutoutOnly;
        view.config.rasterDenoiser = RasterDenoiser::DIRECT;
        view.config.rasterDirectSpatial = false;
        view.config.rasterDirectConfidence = 2;
        view.config.rasterRelaxIterations = 3;
        view.config.cullFlags = CullFlagsBits::Backface;
        view.gtao.radiusWorld = 3.5f;
        view.taa.sampleCount = 16;
        view.lens.dof = true;
        view.lens.focus = 2.5f;
        view.meter.autoExposure = view.meter.autoFocus = true;
        view.meter.focusPoint = {.2f, .3f};
        view.enableMotionBlur = view.enableVignette = view.enableColorGrading = true;
        view.bloom.intensity = .42f;
        view.motionBlur.maxSamples = 8;
        view.exposureOffset = 1.33f;
        view.grading.channelMixer[2][1] = -.123f;
        view.hdrViewLUT = 1;
        view.renderSamples = 1024;
        streaming.budgetMiB = 512;
        streaming.fixedMip = 3;
        streaming.streamPT = false;
        scene.renderSettings.Capture(view, streaming);
        CHECK(history.Commit(scene, "Render settings", Fields(Section::Settings)) && history.Modified());
        auto edit = history.Step(false);
        CHECK(edit && !edit->NeedsProbeSourceCheck(scene));
        CHECK(ApplyPropertyEdit(scene, *edit, false) && scene.renderSettings == baseline);
        history.Accept(false);
        CHECK(!history.Modified() && ApplyPropertyEdit(scene, *history.Step(true), true));
        history.Accept(true);
        view.ubo.accumulatedFrames = 56;
        view.motionBlur.frameSeconds = .123f;
        view.metered.exposure = 3.f;
        view.display = Display::Normals;
        view.paused = true;
        view.documentOrbitLens = view.lens;
        view.lens = {};
        scene.renderSettings.Capture(view, streaming);
        CHECK(!history.Commit(scene, "Preview", allFields));
        view.display = Display::VisibilityBuffer;
        view.ubo.visibilityDebug = 4;
        scene.renderSettings.Capture(view, streaming);
        CHECK(!history.Commit(scene, "Visibility preview", allFields));
        view.lens = *view.documentOrbitLens;
        view.documentOrbitLens.reset();
        for (auto pipeline : {Pipeline::Realtime, Pipeline::Progressive, Pipeline::Raster})
        {
            view.pipeline = pipeline;
            view.resolutionPercent = pipeline == Pipeline::Realtime ? 73 : pipeline == Pipeline::Progressive ? 150 : 200;
            scene.renderSettings.Capture(view, streaming);
            history.Commit(scene, "Renderer", Fields(Section::Settings));
            CHECK_MSG(SaveDocumentFile(path.c_str(), history.Current(), error), "{}", error);
            SceneData reopened;
            CHECK_MSG(LoadDocumentFile(path.c_str(), reopened, error), "{}", error);
            CHECK(reopened.renderSettings == scene.renderSettings);
            CameraSettings restored;
            GPUScene::TextureStreamingSettings textures;
            reopened.renderSettings.Apply(restored, textures);
            CHECK(restored.blasLODError == view.blasLODError);
            CHECK(restored.pipeline == pipeline && restored.resolutionPercent == view.resolutionPercent &&
                  restored.pendingScale == view.resolutionPercent && restored.pendingGIScale == 71 &&
                  restored.pendingShadowScale == 25 && restored.pendingFogScale == 33);
            CHECK(restored.config.viewFlags == view.config.viewFlags && !restored.config.EffectiveRasterLocalLightSamples());
            restored.config.viewFlags &= ~ViewFlagsBits::RasterSunOnlyShadows;
            CHECK(restored.config.EffectiveRasterLocalLightSamples() == 4 && !restored.config.rasterLightSTBN);
            CHECK(restored.config.frontLayer == RasterFrontLayer::Full);
            CHECK(restored.config.backLayer == RasterBackLayer::IndirectOnly);
            CHECK(restored.config.transmissionShadows);
            CHECK(restored.config.rasterShadowCasters == RasterShadowCasters::CutoutOnly);
            CHECK(restored.config.rasterDenoiser == RasterDenoiser::DIRECT && !restored.config.rasterDirectSpatial &&
                  restored.config.rasterDirectConfidence == 2 && !restored.config.rasterDirectDebug);
            CHECK(restored.config.rasterRelaxIterations == 3);
            CHECK(restored.config.rasterLightSampler == LightSampler::Uniform && restored.config.rasterNEEAT && !restored.config.ptNEEAT);
            CHECK(restored.ubo.neeATHistoryShare == .75f && restored.ubo.neeATMinSamples == 3 &&
                  restored.ubo.neeATWeightExponent == 1.f);
            CHECK(restored.ubo.neeATJitter == 0 && restored.ubo.neeATTopUp == 0 &&
                  restored.ubo.neeATIndependentRNG == 1 && restored.ubo.neeATDenseFeedback == 0 &&
                  restored.ubo.neeATCandidates == 4);
            CHECK(restored.ubo.ptSamplesPerPixel == 7 && !restored.config.ptSharc && restored.taa.sampleCount == 16);
            CHECK(!restored.config.froxel.enabled && restored.config.froxel.lighting == 2 &&
                  !restored.config.froxel.probeLighting && restored.config.froxel.rasterLights == RasterFogLights::SunOnly &&
                  !restored.config.froxel.temporal && !restored.config.froxel.cubic &&
                  restored.config.froxel.startDistance == 7.5f && restored.config.froxel.historyWeight == .82f &&
                  restored.config.froxel.historyMissSamples == 4 &&
                  restored.config.froxel.slices == 320 && !restored.config.froxel.depthCull &&
                  restored.config.froxel.budgetMiB == 160 && restored.config.froxel.depthDistributionScale == 43.5f &&
                  restored.config.transparency == RasterTransparency::AVBOIT &&
                  !restored.config.oitAdaptive && restored.config.oitGridShading && restored.config.oitSlices == 91);
            CHECK(restored.meter.autoExposure && restored.enableBloom && restored.bloom.intensity == .42f &&
                  restored.grading.channelMixer == view.grading.channelMixer && restored.lens == view.lens);
            CHECK(!restored.paused && restored.display == Display::Rendered && !restored.ubo.visibilityDebug &&
                  !restored.ubo.accumulatedFrames &&
                  !restored.metered.exposure && textures.PathTracingMip() == 3);
        }
        CHECK(SDL_RemovePath(path.c_str()));
    }

    void CheckShapeKeys(const char* folder)
    {
        auto scene = Fixture();
        scene.tracks.clear();
        auto mesh = ConstructShared<Asset::Mesh>(GLOBAL_ALLOC, *scene.meshes[0].source);
        for (auto& v : mesh->vertices)
        {
            v.normal = {0, 0, 1};
            v.tangent = {1, 0, 0};
        }
        mesh->targets.resize(5);
        mesh->targets[4].positions.resize(3, float3(0));
        mesh->targets[4].positions[1].z = 2;
        scene.meshes[0].source = mesh;
        scene.instances[0].contributeGI = false;
        auto& node = scene.nodes[0];
        for (int i = 0; i < 5; ++i)
            node.shapeKeys.push_back({Format("Key {}", i), .1f, .25f, .25f});
        auto& clip = scene.clips.front();
        clip.end = 1;
        auto& channel = clip.channels.front();
        channel.path = ChannelPath::Weights;
        channel.interpolation = Interpolation::Cubic;
        auto keys = ConstructShared<ChannelKeys>(GLOBAL_ALLOC);
        keys->times = {0, 1};
        keys->values.resize(12, float4(0));
        keys->values[5].x = 1; // Outgoing tangent for key 5 at time zero.
        keys->values[9].x = 1;
        channel.keys = keys;
        auto& row = scene.meshes.front();
        scene.Evaluate(.5f, 0);
        CHECK(row.PackDeformed(scene.skins, scene.nodes));
        CHECK(row.packed[1].position.z == 1.25f && row.morphed[1].normal.x < 0);
        CHECK(!row.PackDeformed(scene.skins, scene.nodes));
        scene.Evaluate(0, -1);
        CHECK(row.PackDeformed(scene.skins, scene.nodes) && row.packed[1].position.z == .5f);
        DocumentHistory history;
        history.Reset(scene);
        node.shapeKeys[4].weight = -.2f;
        CHECK(history.Commit(scene, "Edit Shape Key", Fields(Section::Nodes)));
        CHECK(ApplyPropertyEdit(scene, *history.Step(false), false));
        history.Accept(false);
        CHECK(node.shapeKeys.size() == 5 && node.shapeKeys[4].weight == .25f);
        CHECK(ApplyPropertyEdit(scene, *history.Step(true), true));
        history.Accept(true);
        CHECK(node.shapeKeys[4].weight == -.2f);
        String error;
        for (bool cooked : {false, true})
        {
            auto file = Format("{}/morph-{}.{}", folder, SDL_GetTicksNS(), cooked ? "fscn" : "fndoc");
            CHECK_MSG(cooked ? CookDesktopScene(file.c_str(), history.Current(), error)
                             : SaveDocumentFile(file.c_str(), history.Current(), error), "{}", error);
            SceneData loaded;
            CHECK_MSG(cooked ? LoadCookedScene(file.c_str(), loaded, error)
                             : LoadDocumentFile(file.c_str(), loaded, error), "{}", error);
            CHECK(SDL_RemovePath(file.c_str()));
            CHECK(loaded.nodes[0].shapeKeys[4].weight == -.2f && !loaded.meshes[0].cooked);
            loaded.Evaluate(.5f, 0);
            CHECK(loaded.meshes[0].PackDeformed(loaded.skins, loaded.nodes));
            CHECK(loaded.meshes[0].packed[1].position.z == 1.25f);
        }

        auto& animator = scene.components.emplace_back(AnimatorComponent());
        animator.owner = node.documentID;
        scene.ResolveAnimators();
        auto& key = node.shapeKeys[4];
        key.weight = .25f;
        ClipSample base{0, 1, .5f};
        ClipSample layer{0, .5f, .5f, ClipSample::Mode::Additive};
        scene.SamplePose({&layer, 1}, {&base, 1});
        CHECK(key.pose == .8125f);
        layer.mode = ClipSample::Mode::FromFirst;
        scene.SamplePose({&layer, 1});
        CHECK(key.pose == .5625f);
        layer.mode = ClipSample::Mode::Override;
        scene.SamplePose({&layer, 1});
        CHECK(key.pose == .4375f);
        key.overrideWeight = 1.f;
        scene.SamplePose({});
        CHECK(key.Value() == 1 && key.pose == .25f);
        mesh->joints.resize(3, glm::uvec4(0));
        mesh->weights.resize(3, float4(1, 0, 0, 0));
        auto& skin = scene.skins.emplace_back();
        skin.joints = {1};
        skin.inverseBind = {mat4(1)};
        scene.nodes[1].world = glm::scale(mat4(1), float3(1, 1, 3));
        row.skin = 0;
        CHECK(row.PackDeformed(scene.skins, scene.nodes) && row.packed[1].position.z == 6);
        row.detached = true;
        CHECK(row.PackDeformed(scene.skins, scene.nodes) && row.packed[1].position.z == 2);
    }

    void CheckArmatures(const char* folder)
    {
        auto scene = Fixture();
        scene.clips.clear();
        scene.tracks.clear();
        scene.nodes[0].name = "Hips";
        scene.nodes[0].joint = scene.nodes[1].joint = true;
        scene.nodes.push_back({.name = "Body"});
        scene.nodes.push_back({.name = "Coat"});
        scene.nodes.push_back({.name = "Hips", .joint = true});
        scene.nodes.push_back({.name = "Key", .parent = 4, .rest = {.position = {3, 0, 0}}, .joint = true});
        scene.order = {0, 1, 2, 3, 4, 5};
        auto geometry = ConstructShared<Asset::Mesh>(GLOBAL_ALLOC, *scene.meshes.front().source);
        geometry->joints.resize(3, glm::uvec4(0));
        geometry->weights.resize(3, float4(1, 0, 0, 0));
        scene.meshes.clear();
        scene.instances.clear();
        auto& skin = scene.skins.emplace_back();
        skin.joints = {1, 0}; // Palette order is deliberately different from hierarchy order.
        skin.inverseBind = {mat4(1), mat4(1)};
        for (uint32_t i = 0; i < 2; ++i)
        {
            scene.meshes.push_back({.source = geometry, .node = int(i + 2), .skin = 0});
            scene.instances.push_back({.node = int(i + 2), .mesh = i, .motionID = i + 1});
        }
        DocumentHistory history;
        history.Reset(scene);
        scene.MigrateArmatures();
        CHECK(scene.components.size() == 2 && skin.root == 0);
        history.Reset(scene);
        auto& coat = scene.components[1];
        String error;
        auto second = scene.nodes[4].documentID;
        CHECK(!scene.BindArmature(coat, scene.nodes[5].documentID, error));
        CHECK(coat.fields.front().target == scene.nodes[0].documentID);
        scene.nodes[5].name = "Different";
        CHECK(!scene.BindArmature(coat, second, error));
        scene.nodes[5].name = "Key";
        scene.nodes.push_back({.name = "Key", .parent = 4, .joint = true});
        scene.order.push_back(6);
        CHECK(!scene.BindArmature(coat, second, error));
        scene.order.pop_back();
        scene.nodes.pop_back();
        CHECK_MSG(scene.BindArmature(coat, second, error), "{}", error);
        CHECK(history.Commit(scene, "Bind coat", Fields(Section::Components)));
        auto check = [](SceneData& data)
        {
            data.Evaluate(0);
            for (auto& mesh : data.meshes)
            {
                CHECK(!mesh.detached);
                mesh.PackDeformed(data.skins, data.nodes);
            }
            CHECK(data.meshes[0].palette[0][3].x == 0 && data.meshes[1].palette[0][3].x == 3);
            CHECK(data.meshes[1].boundJoints == Vector<int>({5, 4}, GLOBAL_ALLOC));
        };
        check(scene);
        CHECK(ApplyPropertyEdit(scene, *history.Step(false), false));
        history.Accept(false);
        CHECK(scene.meshes[1].boundJoints.empty() && !scene.meshes[1].detached);
        CHECK(ApplyPropertyEdit(scene, *history.Step(true), true));
        history.Accept(true);
        check(scene);
        scene.nodes[5].name = "Renamed after binding";
        CHECK(history.Commit(scene, "Rename", Fields(Section::Nodes)));
        for (bool cooked : {false, true})
        {
            auto file = Format("{}/armature-{}.{}", folder, SDL_GetTicksNS(), cooked ? "fscn" : "fndoc");
            CHECK_MSG(cooked ? CookDesktopScene(file.c_str(), history.Current(), error)
                             : SaveDocumentFile(file.c_str(), history.Current(), error),
                      "{}", error);
            SceneData loaded;
            CHECK_MSG(cooked ? LoadCookedScene(file.c_str(), loaded, error)
                             : LoadDocumentFile(file.c_str(), loaded, error),
                      "{}", error);
            CHECK(SDL_RemovePath(file.c_str()));
            check(loaded);
            history.RemapForAppend(loaded);
            CHECK(loaded.components[1].fields.front().target == loaded.nodes[4].documentID);
            CHECK(loaded.components[1].bones.front().target == loaded.nodes[5].documentID);
            SceneData base = Fixture();
            CHECK(base.Append(std::move(loaded)));
            CHECK(base.meshes.back().boundJoints == Vector<int>({7, 6}, GLOBAL_ALLOC));
        }
        Vector<GeometryHandle> geometryHandles{GLOBAL_ALLOC};
        Vector<TextureHandle> textures{GLOBAL_ALLOC};
        scene.DeleteSubtree(4, geometryHandles, textures);
        CHECK(scene.meshes[1].detached && !coat.armatureIssue.empty());
        CHECK(scene.meshes[1].PackDeformed(scene.skins, scene.nodes) && scene.meshes[1].palette.empty());
        CHECK(scene.BindArmature(coat, scene.nodes[0].documentID, error));
        scene.ResolveArmatures();
        CHECK(!scene.meshes[1].detached);
        scene.components.pop_back();
        scene.MigrateArmatures();
        CHECK(scene.components.size() == 1 && scene.meshes[1].detached);
    }

    void CheckInstanceTransforms()
    {
        Transform parent{.position = {13, -1, 2}, .rotation = angleAxis(.9f, float3(0, 1, 0)),
                         .scale = float3(.01f)};
        for (auto scale : {float3(.03f, .2f, .06f), float3(.03f, -.2f, .06f), float3(0, .2f, .06f),
                           float3(.03f, 0, .06f), float3(.03f, .2f, 0), float3(0, -.2f, 0), float3(0)})
        {
            Transform child{.position = {7, 8, -9}, .rotation = angleAxis(.6f, float3(1, 0, 0)), .scale = scale};
            auto world = parent.Matrix() * child.Matrix();
            auto actual = Transform::FromMatrix(world).Matrix();
            CHECK(actual[3] == world[3]);
            for (int axis = 0; axis < 3; ++axis)
                CHECK(length(actual[axis] - world[axis]) <= 1e-5f * length(world[axis]));
        }
    }

    void CheckViewportPlacement()
    {
        const float3 point(3, 2, 4);
        SceneData empty;
        CHECK(empty.PlaceAt(point) == -1);

        auto single = Fixture();
        single.clips[0].channels[0].interpolation = Interpolation::Linear;
        single.Evaluate(0);
        CHECK(single.PlaceAt(point) == 0);
        CHECK(single.nodes[0].rest.position == float3(2.5f, 2, 4));
        single.Evaluate(.5f, 0);
        CHECK(float3(single.nodes[0].world[3]) == float3(3, 2.5f, 4.5f));

        auto group = Fixture();
        group.name = "Dropped scene";
        group.nodes.push_back({.name = "Other", .rest = {.position = {4, 0, 0}}});
        group.order.push_back(2);
        group.instances.push_back({.node = 2, .motionID = 2});
        group.Evaluate(0);
        int root = group.PlaceAt(point);
        CHECK(root == 3 && group.order.front() == root && group.nodes[root].name == group.name);
        CHECK(group.nodes[0].parent == root && group.nodes[2].parent == root && group.nodes[1].parent == 0);
        CHECK(float3(group.nodes[root].OriginWorld()[3]) == point);
        CHECK(float3(group.nodes[0].world[3]) == float3(.5f, 2, 4));
        CHECK(float3(group.nodes[2].world[3]) == float3(4.5f, 2, 4));

        DocumentHistory history;
        history.Reset(single);
        history.RemapForAppend(group);
        CHECK(single.Append(std::move(group)));
        CHECK(history.Commit(single, "Place Asset", allFields));
        SceneData undo, redo;
        CHECK(DecodeDocument(history.Destination(false), undo) && undo.nodes.size() == 2 && undo.instances.size() == 1);
        history.Accept(false);
        CHECK(DecodeDocument(history.Destination(true), redo) && redo.nodes.size() == 6 && redo.instances.size() == 3);
        redo.Evaluate(0);
        CHECK(redo.order[2] == root + 2 && float3(redo.nodes[root + 2].OriginWorld()[3]) == point);
    }

    void CheckHierarchySelection()
    {
        using Row = HierarchyRow;
        const Row a{Row::Node, 4}, b{Row::Node, 0}, c{Row::Node, 2}, d{Row::Node, 1}, view{Row::Viewport, 1};
        const Row displayed[]{a, b, c, d, view};
        HierarchySelection selection;
        auto expect = [&](Row primary, Row anchor, std::initializer_list<Row> items)
        {
            CHECK(selection.rows == Set<Row>(items, GLOBAL_ALLOC));
            CHECK(selection.primary == primary && selection.anchor == anchor);
        };
        selection.Click(c, displayed, false, false);
        selection.Click(a, displayed, false, true);
        expect(a, c, {a, b, c});
        selection.Click(view, displayed, false, true);
        expect(view, c, {c, d, view});
        selection.Click(a, displayed, true, true);
        expect(a, c, {a, b, c, d, view});
        selection.Click(b, displayed, true, false);
        expect(a, c, {a, c, d, view});
        selection.Click(view, displayed, false, false);
        selection.Click(view, displayed, true, false);
        expect({}, {}, {});

        selection.PickNode(b.index, PickMode::Single);
        selection.PickNode(c.index, PickMode::Toggle);
        expect(c, c, {b, c});
        selection.PickNode(-1, PickMode::Toggle);
        expect(c, c, {b, c});
        selection.PickNode(b.index, PickMode::ContextMenu);
        expect(c, c, {b, c});
        // All visible instances of both nodes are outlined, including IDs spanning two words.
        Vector<int> instances(34, a.index, GLOBAL_ALLOC);
        instances[0] = instances[32] = b.index;
        instances[31] = c.index;
        Vector<uint32_t> mask(GLOBAL_ALLOC);
        selection.BuildInstanceMask(instances, mask);
        CHECK(mask.size() == 2 && mask[0] == 0x80000001u && mask[1] == 1);
        selection.PickNode(b.index, PickMode::Toggle);
        expect(c, c, {c});
        selection.PickNode(b.index, PickMode::Toggle);
        selection.PickNode(b.index, PickMode::Single);
        expect(b, b, {b});
        selection.PickNode(b.index, PickMode::ContextMenu);
        expect(b, b, {b});
        selection.PickNode(b.index, PickMode::Single);
        expect({}, {}, {});
        selection.PickNode(a.index, PickMode::Toggle);
        selection.PickNode(b.index, PickMode::Toggle);
        selection.PickNode(d.index, PickMode::ContextMenu);
        expect(d, d, {d});
        selection.PickNode(-1, PickMode::ContextMenu);
        expect({}, {}, {});
        selection.BuildInstanceMask(instances, mask);
        CHECK(mask.empty());

        // A new filter can hide the anchor or rows between the endpoints.
        const Row filtered[]{a, d};
        selection.Replace(c);
        selection.Click(a, filtered, false, true);
        expect(a, a, {a});
        selection.Click(d, filtered, false, true);
        expect(d, a, {a, d});
        selection.Click(view, displayed, true, false);
        selection.Click(a, filtered, true, true);
        expect(a, a, {a, d, view});
        selection.RemapNodes([&](int old) { return old == a.index ? -1 : b.index; });
        expect(b, b, {b, view});
        selection.Remove(view);
        expect(b, b, {b});

        auto scene = Fixture();
        DocumentHistory history;
        history.Reset(scene);
        selection.Click(d, displayed, true, false);
        selection.Click(view, displayed, true, false);
        CHECK(selection.PrimaryNode() == -1);
        Vector<int> cameras(GLOBAL_ALLOC);
        selection.ForVisibilityTargets(view, [&](int i) { cameras.push_back(i); });
        CHECK(cameras.size() == 1 && cameras.front() == view.index && !history.Modified());
        selection.ForVisibilityTargets(d, [&](int i) { scene.nodes[i].visible = false; });
        CHECK(history.Commit(scene, "Set Visibility", Fields(Section::Nodes)));
        CHECK(history.Step(false)->changes.size() == 2 && !scene.nodes[0].visible && !scene.nodes[1].visible);
        CHECK(ApplyPropertyEdit(scene, *history.Step(false), false));
        history.Accept(false);
        CHECK(scene.nodes[0].visible && scene.nodes[1].visible && !history.Step(false));
        CHECK(ApplyPropertyEdit(scene, *history.Step(true), true));
        history.Accept(true);
        CHECK(!scene.nodes[0].visible && !scene.nodes[1].visible);
        selection.Replace(b);
        selection.ForVisibilityTargets(d, [&](int i) { scene.nodes[i].visible = true; });
        CHECK(selection.PrimaryNode() == b.index && !scene.nodes[0].visible && scene.nodes[1].visible);
    }
    void CheckProbeTopology()
    {
        Vector<FQVertex> vertices(GLOBAL_ALLOC);
        Vector<uint32_t> indices(GLOBAL_ALLOC);
        // Split every triangle corner, as at UV seams. Pack several kinds in
        // the same mesh and cross the 16-triangle word boundary.
        auto triangle = [&](int x, int a, int b, int c) {
            for (int i : {a, b, c})
            {
                indices.push_back(uint32_t(vertices.size()));
                FQVertex v{};
                v.position[0] = int16_t(x + (i == 1));
                v.position[1] = int16_t(i == 2);
                v.position[2] = int16_t(i == 3);
                vertices.push_back(v);
            }
        };
        for (int x : {0, 4, 8})
        {
            triangle(x, 0, 2, 1);
            triangle(x, 0, 1, 3);
            triangle(x, 0, 3, 2);
            triangle(x, 1, 2, 3);
        }
        for (int i = 12; i < 24; i += 3) std::swap(indices[i], indices[i + 1]);
        std::swap(indices[24], indices[25]);
        triangle(12, 0, 1, 2);
        triangle(16, 0, 1, 2);
        triangle(16, 0, 3, 1);
        triangle(16, 0, 1, 3);
        triangle(20, 0, 1, 2);
        triangle(24, 0, 0, 1);
        auto info = AnalyzeMeshTopology(vertices, indices);
        CHECK(info->Count(MeshShell::Closed) == 1 && info->Count(MeshShell::Inverted) == 1);
        CHECK(info->Count(MeshShell::Open) == 2 && info->Count(MeshShell::Ambiguous) == 3);
        CHECK(info->windingConflicts == 3 && info->nonManifoldEdges == 1 && info->degenerateTriangles == 1);
        CHECK(info->Shell(0) == MeshShell::Closed && info->Shell(7) == MeshShell::Inverted);
        CHECK(info->Shell(11) == MeshShell::Ambiguous && info->Shell(12) == MeshShell::Open);
        CHECK(info->Shell(15) == MeshShell::Ambiguous && info->Shell(16) == MeshShell::Open);
        CHECK(info->Shell(17) == MeshShell::Ambiguous);
    }

    void CheckSparseProbeGrid()
    {
        // Exercise full-width coordinates without allocating the gap. High X bits
        // must not alias Y when merging adjacent corners.
        constexpr uint32_t n = (1u << 20) + 2;
        CHECK((FProbeGrid{float3(0), float3(101), uint3(102)}.Size() == 102u * 102 * 102));
        FProbeVolume v;
        v.grid = {float3(0), float3(n - 1), uint3(n)};
        Vector<uint3> cells({{2, 0, 0}, {3, 0, 0}, {3, 1, 1}, uint3(n - 2)}, GLOBAL_ALLOC);
        CHECK(v.grid.ValidBounds() && !v.grid.Size());
        CHECK(!FProbeSparseGrid::Build(v.grid, cells, 25));
        v.sparse = FProbeSparseGrid::Build(v.grid, cells, 26);
        CHECK(v.BaseCount() == 26 && v.BaseCellCount() == 4 && v.CoarseTileCount() == 3);
        CHECK(v.sparse->vertices.back() == uint3(n - 1));
        CHECK(v.BaseCellAt(uint3(n - 1)) == ~0u && v.BaseCellAt({2, 1, 0}) == ~0u);
        for (uint32_t i = 0; i < cells.size(); ++i)
        {
            CHECK(v.BaseCellAt(cells[i]) == i);
            for (uint32_t k = 0; k < 8; ++k)
            {
                uint3 c(k & 1, (k >> 1) & 1, k >> 2);
                CHECK(v.sparse->vertices[v.BaseCorner(i, c)] == cells[i] + c);
            }
        }
        // Shared face across a tile boundary, then a shared edge.
        CHECK(v.BaseCorner(0, uint3(1)) == v.BaseCorner(1, {0, 1, 1}));
        CHECK(v.BaseCorner(1, {0, 1, 1}) == v.BaseCorner(2, uint3(0)));
        std::swap(cells[0], cells[1]);
        CHECK(!FProbeSparseGrid::Build(v.grid, cells));
    }

    void CheckProbeNodes()
    {
        SceneData scene;
        scene.nodes.push_back({.name = "Parent", .rest = {.position = {5, 0, 0}, .scale = {2, 1, 1}}});
        scene.nodes.push_back({.name = "Probe", .parent = 0, .rest = {.position = {1, 2, 3}, .scale = {1, 2, 3}}});
        scene.order = {0, 1};
        auto& region = scene.probeRegions.emplace_back();
        region.node = 1;
        region.grid = {{-1, -2, -1}, {1, 2, 1}};
        scene.probes.spacing = 1;
        auto grid = scene.ProbeWorldGrid(region);
        CHECK(grid.lower == float3(5, -2, 0) && grid.upper == float3(9, 6, 6) && grid.counts == uint3(5, 9, 7));
        CHECK(grid.Step() == float3(1));
        auto baked = ConstructShared<FProbeVolume>(GLOBAL_ALLOC);
        baked->grid = grid;
        CHECK(baked->SetFullCoverage());
        baked->layoutHash = scene.ProbeLayout().hash;
        scene.probes.field = baked;
        CHECK(scene.ProbeGridMatches());
        scene.nodes[1].rest.rotation = angleAxis(.72f, float3(0, 1, 0));
        scene.nodes[0].rest.rotation = angleAxis(.38f, float3(0, 0, 1));
        CHECK(!scene.ProbeGridMatches());
        auto snapped = scene.ProbeLayout().grid;
        CHECK(snapped.axes == mat3(1) && snapped.Step() == float3(1) && snapped.lower == floor(snapped.lower));
        auto rotated = scene.ProbeWorldGrid(region);
        const mat4 world = scene.nodes[0].rest.Matrix() * scene.nodes[1].rest.Matrix();
        auto expected = FSerializedBounds::Empty();
        auto localCorners = region.grid.Corners(), worldCorners = rotated.Corners();
        for (int corner = 0; corner < 8; ++corner)
        {
            float3 p = world * float4(localCorners[corner], 1);
            CHECK(distance(worldCorners[corner], p) < 1e-5f);
            CHECK(all(greaterThanEqual(p, snapped.lower)) && all(lessThanEqual(p, snapped.upper)));
            expected += p;
        }
        HierarchySelection selection;
        selection.Replace({HierarchyRow::Node, 1});
        auto bounds = selection.FrameBounds(scene);
        CHECK(distance(bounds.min, expected.min) < 1e-5f && distance(bounds.max, expected.max) < 1e-5f);
        rotated.upper.y += 2;
        CHECK(scene.SetProbeWorldGrid(region, rotated) && region.grid.axes == mat3(1));
        rotated = scene.ProbeWorldGrid(region);
        CHECK(std::abs(region.grid.upper.y - 3.f) < 1e-5f && rotated.counts.y == 11);
        DocumentHistory h;
        h.Reset(scene);
        scene.nodes[1].rest.position.x += 2;
        scene.nodes[1].visible = false;
        CHECK(!scene.ProbeVisible(region) && scene.ProbeWorldGrid(region).lower != rotated.lower);
        CHECK(h.Commit(scene, "Move probe", Fields(Section::Nodes)));
        CHECK(ApplyPropertyEdit(scene, *h.Step(false), false));
        CHECK(scene.ProbeVisible(region) && scene.ProbeWorldGrid(region) == rotated);
        Vector<GeometryHandle> geometry(GLOBAL_ALLOC);
        Vector<TextureHandle> density(GLOBAL_ALLOC);
        int root = 0;
        scene.DeleteSubtrees({&root, 1}, geometry, density);
        CHECK(scene.probeRegions.empty() && !scene.probes.field);

        SceneData created;
        auto& field = created.probeRegions.emplace_back();
        field.grid = grid;
        created.probes.spacing = 1;
        created.CreateProbeOwner(field);
        CHECK(created.ProbeWorldGrid(field) == grid);
        CHECK(created.nodes[field.node].RestAtOrigin(float3(0)).position == (grid.lower + grid.upper) * .5f);
    }

    void CheckReflectionFit()
    {
        auto scene = Fixture();
        scene.nodes[0].rest.rotation = angleAxis(.6f, float3(0, 1, 0));
        scene.nodes[0].rest.scale = {-2, 1, 4};
        scene.nodes.push_back({.name = "Room", .parent = 0, .rest = {.position = {5, 3, 2}}});
        scene.nodes.push_back({.name = "Wall", .parent = 2});
        scene.nodes.push_back({.name = "Hidden", .parent = 2, .rest = {.position = {100, 0, 0}}, .visible = false});
        scene.order = {0, 1, 2, 3, 4};
        scene.instances.push_back({.node = 3, .motionID = 2});
        scene.instances.push_back({.node = 4, .motionID = 3});
        auto& owner = scene.nodes[1];
        owner.documentID = 17;
        owner.rest.position = {1, 1, 1};
        owner.origin = {.5f, 0, -.25f};
        scene.Evaluate(0);
        auto& component = scene.components.emplace_back();
        component.type = "ReflectionProbe";
        component.owner = owner.documentID;
        auto& probe = component.reflection;
        probe.offset = {.5f, 1, 0};
        probe.bakedOrigin = probe.Origin(owner.OriginWorld());
        DocumentHistory history;
        history.Reset(scene);
        HierarchySelection selection;
        selection.Replace({HierarchyRow::Node, 2});
        selection.PickNode(1, PickMode::Toggle);
        CHECK(!FitReflectionProbe(scene, owner, probe, &selection));
        CHECK(distance(probe.boxCenter, float3(4, 2.5f, 1.25f)) < 1e-5f);
        CHECK(distance(probe.halfSize, float3(.75f, 1, .125f)) < 1e-5f);
        auto box = probe.BoxWorld(owner.OriginWorld());
        CHECK(distance(float3(box[3]), float3(scene.nodes[3].world * float4(.5f, .5f, 0, 1))) < 1e-5f);
        CHECK(probe.MatchesOrigin(owner.OriginWorld()) && probe.Valid());
        CHECK(history.Commit(scene, "Fit Reflection Probe", Fields(Section::Components)));
        CHECK(ApplyPropertyEdit(scene, *history.Step(false), false));
        CHECK(probe.boxCenter == float3(0) && probe.halfSize == float3(2));

        CHECK(!FitReflectionProbe(scene, owner, probe));
        CHECK(distance(probe.boxCenter, float3(1.5f, 1, .25f)) < 1e-5f);
        CHECK(distance(probe.halfSize, float3(3.25f, 2.5f, 1.125f)) < 1e-5f);
        probe.blend = 0;
        CHECK(!FitReflectionProbe(scene, owner, probe, &selection) && probe.halfSize.z > 0);
        auto previous = probe;
        selection.Replace({HierarchyRow::Node, 1});
        CHECK(FitReflectionProbe(scene, owner, probe, &selection));
        owner.world[0] = float4(0);
        CHECK(FitReflectionProbe(scene, owner, probe));
        CHECK(probe.boxCenter == previous.boxCenter && probe.halfSize == previous.halfSize);
    }

    void CheckProbeSourceEdits()
    {
        auto scene = Fixture();
        scene.probeRegions.resize(2);
        auto& draft = scene.probeRegions.front();
        scene.CreateProbeOwner(draft);
        auto& baked = scene.probeRegions.back();
        baked.name = "Baked";
        scene.CreateProbeOwner(baked);
        scene.probes.field = ConstructShared<FProbeVolume>(GLOBAL_ALLOC);
        DocumentHistory history;
        history.Reset(scene);
        auto commit = [&](Section section, bool needsCheck)
        {
            CHECK(history.Commit(scene, "Edit", Fields(section)));
            CHECK(history.Step(false)->NeedsProbeSourceCheck(scene) == needsCheck);
        };

        draft.grid.upper.x += 2;
        commit(Section::Settings, false);
        scene.probes.samples *= 2;
        scene.probes.spacing *= .5f;
        commit(Section::Settings, false);
        baked.minLevel++;
        commit(Section::Settings, false);
        scene.nodes[draft.node].rest.position.y += 1;
        commit(Section::Nodes, false);

        // The probe can share a hierarchy with a light or mesh.
        scene.nodes[1].parent = draft.node;
        commit(Section::Nodes, true);
        scene.nodes[draft.node].rest.position.y += 1;
        commit(Section::Nodes, true);
        scene.nodes[scene.instances.front().node].rest.position.x += 1;
        commit(Section::Nodes, true);

        // Sky and probe controls can change in the same settings transaction.
        scene.probes.surfaceCache = !scene.probes.surfaceCache;
        scene.environmentPower += 1;
        commit(Section::Settings, true);
        scene.environmentMap = ConstructShared<FTexture>(GLOBAL_ALLOC, GLOBAL_ALLOC);
        commit(Section::Settings, true);
        scene.probes.field.reset();
        commit(Section::Settings, true);
        auto restore = history.Step(false);
        CHECK(ApplyPropertyEdit(scene, *restore, false));
        history.Accept(false);
        CHECK(scene.probes.field && history.Step(true)->NeedsProbeSourceCheck(scene));
    }

    void CheckGIContributors()
    {
        auto scene = Fixture();
        scene.clips.clear();
        scene.tracks.clear();
        scene.nodes.push_back({.name = "Excluded"});
        scene.meshes.insert(scene.meshes.begin(),
                            {.source = ConstructShared<Asset::Mesh>(GLOBAL_ALLOC, *scene.meshes[0].source), .node = 2});
        scene.instances.front().mesh = 1;
        scene.instances.insert(scene.instances.begin(), {.node = 2, .mesh = 0, .motionID = 2, .contributeGI = false});
        auto mask = scene.ProbeContributors();
        CHECK(mask.size() == 2 && !mask[0] && mask[1]);
        FProbeVolume field;
        field.sourceHash = scene.ProbeSourceHash(field);
        auto lm = scene.BakeStamp(false);
        auto apv = scene.BakeStamp(true);
        // The same material still belongs to an included instance.
        auto material = scene.materials[0];
        scene.materials[0].emissiveFactor.x += 1;
        CHECK(!scene.MatchesProbeSource(field) && scene.BakeStamp(false) != lm && scene.BakeStamp(true) != apv);
        scene.materials[0] = material;
        scene.instances.erase(scene.instances.begin());
        scene.meshes.erase(scene.meshes.begin());
        scene.instances[0].mesh = 0;
        CHECK(scene.MatchesProbeSource(field) && scene.BakeStamp(false) == lm && scene.BakeStamp(true) == apv);
        scene.instances[0].contributeGI = false;
        CHECK(!scene.MatchesProbeSource(field));
        CHECK(!scene.ProbeContributors()[0]);
    }

    void CheckBakeAssetHashes()
    {
        auto scene = Fixture();
        scene.clips.clear();
        scene.tracks.clear();
        auto mesh = ConstructShared<Asset::Mesh>(GLOBAL_ALLOC, *scene.meshes[0].source);
        mesh->lightmapUV = {{0, 0}, {1, 0}, {0, 1}};
        scene.meshes[0].source = mesh;
        auto image = ConstructShared<FTexture>(GLOBAL_ALLOC, GLOBAL_ALLOC);
        image->Initialize(RHIResourceFormat::R8G8B8A8Srgb, RHITextureDimension::E2D, 1);
        image->bytes = scene.textures[1].image->bytes;
        scene.textures[1].image = image;
        scene.materials[0].normalTexture = 0;
        scene.environmentMap = ConstructShared<FTexture>(GLOBAL_ALLOC, *image);
        scene.environmentSunMode = EnvironmentSunMode::Off; // Test sky-only transfer with no fixed sun bounce.

        FLightmap authored, unwrapped{.meshLocal = true};
        FProbeVolume probes, prt;
        prt.transfer.resize(1);
        auto uv1 = scene.LightmapSourceHash(authored);
        auto lm = scene.LightmapSourceHash(unwrapped);
        probes.sourceHash = scene.ProbeSourceHash(probes);
        prt.sourceHash = scene.ProbeSourceHash(prt);
        auto check = [&](bool lmMatches, bool probeMatches)
        {
            CHECK((scene.LightmapSourceHash(unwrapped) == lm) == lmMatches);
            CHECK(scene.MatchesProbeSource(probes) == probeMatches);
        };

        auto replacement = ConstructShared<Asset::Mesh>(GLOBAL_ALLOC, *mesh);
        scene.meshes[0].source = replacement;
        auto pixels = ConstructShared<FTexture>(GLOBAL_ALLOC, *image);
        scene.textures[1].image = pixels;
        check(true, true);
        replacement->lightmapUV[0].x = .25f;
        CHECK(scene.LightmapSourceHash(authored) != uv1);
        check(true, true);
        replacement->vertices[1].position.x = 2;
        check(false, false);
        replacement->vertices[1].position.x = 1;
        std::swap(replacement->indices[1], replacement->indices[2]);
        check(false, false);
        scene.meshes[0].source = mesh;
        check(true, true);

        pixels->bytes[0] ^= 1;
        check(false, false);
        pixels->Initialize(RHIResourceFormat::R8G8B8A8Unorm, RHITextureDimension::E2D, 1);
        pixels->bytes = image->bytes;
        check(false, false);
        scene.textures[1].image = image;
        auto normal = ConstructShared<FTexture>(GLOBAL_ALLOC, *scene.textures[0].image);
        scene.textures[0].image = normal;
        check(true, true);
        normal->bytes[0] ^= 1;
        check(false, true);
        normal->bytes[0] ^= 1;
        scene.environmentMap->bytes[0] ^= 1;
        check(false, false);
        CHECK(scene.MatchesProbeSource(prt));

        scene.environmentSunMode = EnvironmentSunMode::Auto;
        scene.probeSunSource = ProbeSunSource::HDRI;
        prt.bakeOptions |= FProbeVolume::SunAzimuth;
        prt.sun.resize(1);
        prt.sunHalfArc = radians(30.f);
        prt.sunCenter = normalize(float3(-.7f, -.4f, .01f));
        prt.sunTangent = normalize(float3(-prt.sunCenter.z, 0, prt.sunCenter.x));
        prt.sourceHash = scene.ProbeSourceHash(prt);
        for (float angle : {-30.f, -15.f, 0.f, 15.f, 30.f, 55.f})
        {
            auto d = prt.SunDirection(radians(angle));
            CHECK(d.y == prt.sunCenter.y && std::abs(length(d) - 1) < 1e-5f);
            CHECK(std::abs(prt.ProjectSunAngle(d) - radians(std::min(angle, 30.f))) < 1e-5f);
            scene.environmentAzimuth = angle;
            CHECK(scene.MatchesProbeSource(prt));
        }
        scene.environmentUseShadow = !scene.environmentUseShadow;
        CHECK(!scene.MatchesProbeSource(prt));
    }

    void CheckTransformHistory()
    {
        auto scene = Fixture();
        scene.nodes.push_back({.name = "Second"});
        scene.order.push_back(2);
        scene.nodes.push_back({.name = "Frozen", .world = glm::translate(mat4(1), float3(3, 2, 1))});
        DocumentHistory history;
        history.Reset(scene);
        auto before = history.Current();
        scene.nodes[0].AlignPose({.position = {2, 3, 4}, .rotation = angleAxis(.5f, float3(0, 1, 0))});
        scene.nodes[2].rest.scale = scene.nodes[2].animationScaleFactor = {2, 3, 4};
        scene.Evaluate(.5f);
        const int targets[] = {0, 1, 2, 2};
        CHECK(history.CommitTransforms(scene, "Transform Selection", targets));
        auto* edit = history.Step(false);
        CHECK(edit->changes.size() == 2 && edit->changes[0].index == 0 && edit->changes[1].index == 2);
        CHECK(edit->changes[1].fields == Vector<StringView>({"rest.scale", "animationScaleFactor"}, GLOBAL_ALLOC));
        CHECK(edit->NeedsProbeSourceCheck(scene) && !history.Commit(scene, "Verify snapshot", allFields));
        CHECK(ApplyPropertyEdit(scene, *edit, false));
        history.Accept(false);
        CHECK(history.Current() == before && scene.nodes[0].animationTranslationOffset == float3(0) &&
              scene.nodes[2].animationScaleFactor == float3(1));
        CHECK(!history.CommitTransforms(scene, "No change", targets) && history.Step(true));
        CHECK(ApplyPropertyEdit(scene, *history.Step(true), true));
        history.Accept(true);
        CHECK(scene.nodes[0].animationTranslationOffset == float3(2, 3, 4) &&
              scene.nodes[2].animationScaleFactor == float3(2, 3, 4));

        // A stale target must trigger a full capture before any earlier target is replaced.
        before = history.Current();
        scene.nodes[0].rest.position.x += 1;
        scene.nodes[2].documentID = history.AllocateID();
        CHECK(history.CommitTransforms(scene, "Replaced node", targets) && history.Destination(false) == before);
        scene.nodes.emplace_back().name = "New";
        scene.order.push_back(4);
        CHECK(history.CommitTransforms(scene, "New node", targets));
        CHECK(!history.Commit(scene, "Verify hierarchy", allFields));
    }

    void CheckMoveToView()
    {
        auto scene = Fixture();
        scene.nodes[0].parent = 2;
        scene.nodes[0].rest.rotation = angleAxis(.7f, float3(1, 0, 0));
        scene.nodes[0].rest.scale = {1, -2, 3};
        scene.nodes[0].animationRotationOffset = angleAxis(.2f, float3(0, 0, 1));
        scene.nodes[1].rest.position = {2, 1, 0};
        scene.nodes[1].origin = {.5f, 1, -.5f};
        scene.nodes.push_back({.name = "Parent", .rest = {.position = {5, 1, 3},
                                                         .rotation = angleAxis(.5f, float3(0, 1, 0)),
                                                         .scale = {-2, 3, 1}}});
        scene.nodes.push_back({.name = "Other", .rest = {.position = {-1, 1, 3}}});
        scene.order = {2, 0, 1, 3};
        scene.Evaluate(.5f);
        HierarchySelection selection;
        selection.Replace({HierarchyRow::Node, 3});
        selection.PickNode(0, PickMode::Toggle);
        selection.PickNode(1, PickMode::Toggle);
        auto before = scene.nodes;
        Transform view{.position = {7, 3, -2}, .rotation = angleAxis(1.f, float3(0, 0, 1))};
        auto delta = selection.Alignment(scene, selection.PrimaryNode(), view, true);
        CHECK(mat3(delta) == mat3(1));
        selection.ForTransformRoots(scene, [](int) { return false; }, [&](int i)
        {
            scene.nodes[i].AlignPose(selection.TransformRoot(scene, i, delta, false, false));
        });
        scene.Evaluate(.5f);
        CHECK(distance(float3(scene.nodes[1].OriginWorld()[3]), view.position) < 1e-5f);
        CHECK(scene.nodes[1].rest.position == before[1].rest.position);
        CHECK(distance(float3(scene.nodes[3].world[3] - before[3].world[3]), float3(delta[3])) < 1e-5f);
        for (int i : selection.Nodes())
        {
            CHECK(mat3(scene.nodes[i].world) == mat3(before[i].world));
            CHECK(scene.nodes[i].rest.rotation == before[i].rest.rotation);
            CHECK(scene.nodes[i].animationRotationOffset == before[i].animationRotationOffset);
            CHECK(scene.nodes[i].rest.scale == before[i].rest.scale);
        }
    }

    void CheckBatchActions()
    {
        auto scene = Fixture();
        scene.nodes[1].rest.position = {0, 3, 0};
        scene.nodes.push_back({.name = "Second", .rest = {.position = {4, 0, 0}}});
        scene.nodes.push_back({.name = "Child", .parent = 2});
        scene.nodes.push_back({.name = "Keep", .rest = {.position = {20, 0, 0}}});
        scene.order = {0, 1, 2, 3, 4};
        scene.instances.push_back({.node = 2, .motionID = 2});
        scene.instances.push_back({.node = 4, .motionID = 3});
        scene.cameras.push_back({.node = 3});
        scene.cameras.push_back({.node = 4});
        scene.Evaluate(0);
        HierarchySelection selection;
        selection.Replace({HierarchyRow::Viewport, 3});
        selection.PickNode(0, PickMode::Toggle);
        CHECK(!selection.MultipleNodes());
        selection.PickNode(2, PickMode::Toggle);
        selection.PickNode(1, PickMode::Toggle);
        selection.PickNode(0, PickMode::ContextMenu);
        CHECK(selection.MultipleNodes() && selection.PrimaryNode() == 1);
        CHECK(selection.Nodes() == Vector<int>({0, 1, 2}, GLOBAL_ALLOC));
        auto bounds = selection.FrameBounds(scene);
        CHECK(bounds.max.x == 5 && bounds.max.y > 3 && bounds.min.x < 0);

        DocumentHistory h;
        h.Reset(scene);
        CHECK(selection.SetOrigins(scene, true));
        CHECK(scene.nodes[0].origin == float3(.5f, .5f, 0) && scene.nodes[2].origin == scene.nodes[0].origin);
        CHECK(scene.nodes[1].origin == float3(0) && scene.nodes[4].origin == float3(0));
        CHECK(h.Commit(scene, "Set Origin", Fields(Section::Nodes)) && h.Step(false)->changes.size() == 2);
        CHECK(selection.SetOrigins(scene, false));
        CHECK(scene.nodes[1].origin == float3(0, -3, 0) && scene.nodes[2].origin == float3(-4, 0, 0));

        // The primary child aligns with the view through its parent. Its local pose stays intact.
        auto delta = selection.Alignment(scene, selection.PrimaryNode(), {.position = {6, 5, 1}});
        Vector<int> roots(GLOBAL_ALLOC);
        selection.ForTransformRoots(scene, [](int) { return false; }, [&](int i)
        {
            roots.push_back(i);
            scene.nodes[i].AlignPose(selection.TransformRoot(scene, i, delta, false, false));
        });
        CHECK(roots == Vector<int>({0, 2}, GLOBAL_ALLOC));
        scene.Evaluate(0);
        CHECK(float3(scene.nodes[1].world[3]) == float3(6, 5, 1));
        CHECK(float3(scene.nodes[2].world[3]) == float3(10, 2, 1));
        CHECK(scene.nodes[1].rest.position == float3(0, 3, 0));
        // Rotate and scale around the active pivot, including an object under a translated parent.
        auto pivot = glm::translate(mat4(1), float3(6, 5, 1));
        auto turn = glm::rotate(mat4(1), radians(90.f), float3(0, 0, 1));
        auto spun = selection.TransformRoot(scene, 2, pivot * turn * inverse(pivot), false, false);
        CHECK(length(spun.position - float3(9, 9, 1)) < 1e-5f && spun.scale == float3(1));
        auto grow = glm::scale(pivot, float3(2)) * inverse(pivot);
        auto scaled = selection.TransformRoot(scene, 2, grow, true, false);
        CHECK(scaled.position == float3(14, -1, 1) && scaled.scale == float3(2));
        auto local = selection.TransformRoot(scene, 3, grow, true, false);
        CHECK(local.position == float3(4, -3, 0) && local.scale == float3(2));
        roots.clear();
        selection.ForTransformRoots(scene, [](int i) { return i == 1; }, [&](int i) { roots.push_back(i); });
        CHECK(roots == Vector<int>({0, 1, 2}, GLOBAL_ALLOC));

        h.Reset(scene);
        Vector<GeometryHandle> geometry(GLOBAL_ALLOC);
        Vector<TextureHandle> density(GLOBAL_ALLOC);
        auto cameras = scene.DeleteSubtrees(selection.Nodes(), geometry, density);
        CHECK(cameras.size() == 3 && cameras[0] == -1 && cameras[1] == -1 && cameras[2] == 0);
        CHECK(scene.order.size() == 1 && scene.order.front() == 4 && scene.lights.empty());
        CHECK(geometry.empty() && scene.meshes.size() == 1 && scene.instances.front().node == 4);
        CHECK(h.Commit(scene, "Delete Selection", allFields));
        SceneData restored;
        CHECK(DecodeDocument(h.Destination(false), restored) && restored.order.size() == 5);
        CHECK(restored.cameras.size() == 3 && restored.instances.size() == 3 && restored.lights.size() == 1);
        h.Accept(false);
        CHECK(!h.Step(false) && DecodeDocument(h.Destination(true), restored) && restored.order.size() == 1);
    }

    String CachedBake(char const* root, Span<const uint8_t> payload, char const* extension)
    {
        char name[40];
        auto id = FUUID::FromBytes(payload.data(), payload.size());
        return Format("{}/Library/Baked/{}{}", root, id.Format(name, sizeof(name)), extension);
    }

    String ReadSceneSource(String const& path)
    {
        auto file = AssetBytes::Open(path);
        CHECK(file);
        return {reinterpret_cast<char const*>(file.data()), file.size()};
    }

    void CheckDesktopCook(char const* folder)
    {
        auto scene = Fixture();
        scene.materials[0].baseColorFactor = float4(1, 1, 1, .75f);
        scene.materials[0].transmissionFactor = .4f;
        scene.textures[1].opaqueAlpha = true;
        CHECK(scene.materials[0].alphaMode == GSAlphaMode::Stochastic &&
              scene.materials[0].alphaCutoff == .5f && !scene.materials[0].unlit);
        auto stamp = scene.BakeStamp(true);
        scene.materials[0].alphaMode = GSAlphaMode::Discard;
        scene.materials[0].alphaCutoff = .625f;
        scene.materials[0].unlit = 1;
        CHECK(scene.BakeStamp(true) == stamp);
        auto receiver = ConstructShared<Asset::Mesh>(GLOBAL_ALLOC, *scene.meshes[0].source);
        receiver->lightmapUV = {float2(0), float2(1, 0), float2(0, 1)};
        scene.meshes[0].source = receiver;
        auto color = ConstructShared<FTexture>(GLOBAL_ALLOC, GLOBAL_ALLOC);
        color->Initialize(RHIResourceFormat::R8G8B8A8Srgb, RHITextureDimension::E2D, 7, 5);
        color->bytes.resize(color->GetSize(), 189);
        color->GenerateMips();
        scene.textures.push_back({.image = color, .name = "Color"});
        scene.textures.push_back({.image = color, .name = "Color alias"});
        auto skinned = ConstructShared<Asset::Mesh>(GLOBAL_ALLOC, *scene.meshes[0].source);
        skinned->joints.resize(3, glm::uvec4(0));
        skinned->weights.resize(3, float4(1, 0, 0, 0));
        auto& skin = scene.skins.emplace_back();
        skin.joints.push_back(1);
        skin.inverseBind.push_back(mat4(1));
        scene.meshes.push_back({.source = skinned, .node = 1, .skin = 0});
        auto curve = ConstructShared<Asset::Curve>(GLOBAL_ALLOC);
        curve->leaves.push_back({{0, 0, 0}, .1f, {0, 1, 0}, .1f});
        curve->bounds = {float3(-.1f), float3(1.1f)};
        auto hair = ConstructShared<Asset::Mesh>(GLOBAL_ALLOC);
        hair->curve = curve;
        scene.meshes.push_back({.source = hair, .node = 1});
        scene.nodes[1].tag = "test.rig";
        scene.nodes[1].documentID = 290;
        scene.nodes[0].rest.position = {9, 2, -3};
        scene.nodes[0].rest.rotation = angleAxis(.6f, float3(0, 1, 0));
        scene.nodes[1].rest.position = {1, 2, 3};
        scene.nodes[1].origin = {.5f, 0, -.25f};
        auto& reflection = scene.components.emplace_back();
        reflection.type = "ReflectionProbe";
        reflection.owner = scene.nodes[1].documentID;
        reflection.reflection.halfSize = {2, 3, 4};
        reflection.reflection.boxCenter = {1, -.5f, 2};
        reflection.reflection.offset = {.25f, 0, .75f};
        // Cook reads the authored hierarchy before viewport world matrices exist.
        auto captureLocal = scene.nodes[1].origin + reflection.reflection.offset;
        reflection.reflection.bakedOrigin = float3(scene.nodes[0].rest.Matrix() * scene.nodes[1].rest.Matrix() *
                                                   float4(captureLocal, 1));
        reflection.reflection.referenceSH[8] = -.25f;
        reflection.reflection.normalization = 2;
        auto capture = ConstructShared<FTexture>(GLOBAL_ALLOC, GLOBAL_ALLOC);
        capture->Initialize(RHIResourceFormat::E5B9G9R9Ufloat, RHITextureDimension::ECube, 16, 16, 1, 5, 6);
        capture->bytes.resize(capture->GetSize(), 61);
        reflection.reflection.capture = capture;
        auto probes = ConstructShared<FProbeVolume>(GLOBAL_ALLOC);
        probes->grid = {{0, 0, 0}, {2, 2, 2}, {2, 2, 2}};
        CHECK(probes->SetFullCoverage());
        probes->probes.resize(8);
        probes->probes[3].rgb[0] = 0x3800;
        probes->validity = {0xbfu};
        auto positions = probes->grid.Corners();
        probes->samplePositions.assign(positions.begin(), positions.end());
        probes->samplePositions[3].x += .1f;
        probes->cells.push_back(~0u);
        probes->cellVisibility.push_back({0x15, 0xaa, 0x15, 0xaa, 0x15, 0xaa, 0x15, 0xaa});
        auto& settings = scene.probes;
        CHECK(settings.precomputeRadianceTransfer && settings.surfaceCache &&
              settings.lightSamplerMode == LightSampler::BVH);
        CHECK(ProbePresets::Balanced.Matches(settings) && !settings.adaptiveSampling);
        settings.Adopt(*probes);
        CHECK(!settings.precomputeRadianceTransfer && !settings.surfaceCache &&
              settings.lightSamplerMode == LightSampler::Uniform);
        settings.field = probes;
        settings.adaptiveGather = true;
        settings.guide = ProbeGuide::Uniform;
        settings.targetGatherRSE = .025f;
        settings.maxGatherSamples = 12345;
        settings.trainingSamples = 8191;
        settings.adaptiveTraining = true;
        settings.stopAtCacheRSE = settings.perProbeRSE = true;
        settings.requiredConvergence = 97;
        settings.initialTrainingSamples = 231;
        settings.maxCellSamples = 7001;
        settings.targetCacheRSE = .075f;
        settings.absoluteTrainingTolerance = 2.5e-5f;
        scene.probeRegions.resize(3);
        auto& primary = scene.probeRegions[0];
        primary.grid = {{0, 0, 0}, {2, 2, 2}};
        primary.maxLevel = 0;
        scene.CreateProbeOwner(primary);
        auto& detail = scene.probeRegions[1];
        detail.name = "Detail";
        detail.grid = {{-.2f, -.2f, -.2f}, {.2f, .2f, .2f}};
        detail.minLevel = 1;
        scene.CreateProbeOwner(detail);
        const int probeNode = detail.node;
        scene.nodes[probeNode].rest.scale = {2, 1, 1};
        scene.nodes[probeNode].rest.rotation = angleAxis(.61f, float3(0, 1, 0));
        scene.nodes[probeNode].rest.position = {1, 1, 1};
        auto& draft = scene.probeRegions[2];
        draft.name = "Hidden";
        draft.grid = {{-14.4f, -.4f, -14.4f}, {14.4f, 4.9f, 12.4f}};
        draft.grid.axes = mat3_cast(angleAxis(.3f, float3(0, 1, 0)));
        scene.CreateProbeOwner(draft);
        scene.nodes[draft.node].visible = false;
        auto layout = scene.ProbeLayout();
        CHECK(layout.grid == probes->grid && layout.levels == 2 && layout.regions.size() == 2);
        probes->layoutHash = layout.hash;
        probes->sourceHash = scene.ProbeSourceHash(*probes);
        CHECK(scene.ProbeGridMatches());
        std::swap(primary, detail);
        CHECK(scene.ProbeGridMatches());
        std::swap(primary, detail);
        detail.minLevel = 2;
        CHECK(!scene.ProbeGridMatches() && scene.ProbeLayout().grid == probes->grid);
        detail.minLevel = 1;
        DocumentHistory history;
        history.Reset(scene);
        String path = Format("{}/cook-\u7eb9\u7406-{}.fscn", folder, SDL_GetTicksNS()), error;
        auto authored = Format("{}.fndoc", path);
        CHECK_MSG(SaveDocumentFile(authored.c_str(), history.Current(), error), "{}", error);
        Vector<uint8_t> encoded(GLOBAL_ALLOC);
        CHECK(EncodeProbeVolume(*probes, encoded));
        auto cached = CachedBake(folder, encoded, ".fapv");
        CHECK(AssetBytes::Open(cached));
        auto source = ReadSceneSource(authored);
        CHECK(source.find(".fapv") == String::npos && source.find("Library/") == String::npos);
        SceneData reopened;
        CHECK_MSG(LoadDocumentFile(authored.c_str(), reopened, error), "{}", error);
        CHECK(reopened.materials[0].baseColorFactor.w == .75f && reopened.materials[0].transmissionFactor == .4f &&
              reopened.materials[0].alphaMode == GSAlphaMode::Discard && reopened.textures[1].opaqueAlpha &&
              reopened.materials[0].alphaCutoff == .625f && reopened.materials[0].unlit == 1);
        auto checkReflection = [&](SceneData const& data)
        {
            auto c = std::ranges::find(data.components, "ReflectionProbe", &ScriptComponent::type);
            CHECK(c != data.components.end() && c->owner == data.nodes[1].documentID);
            CHECK(c->reflection.referenceSH[8] == -.25f && c->reflection.halfSize == float3(2, 3, 4));
            CHECK(c->reflection.boxCenter == float3(1, -.5f, 2) && c->reflection.offset == float3(.25f, 0, .75f));
            CHECK(c->reflection.normalization == 2 && c->reflection.Valid() && c->reflection.capture);
            CHECK(c->reflection.capture->GetFormat() == RHIResourceFormat::E5B9G9R9Ufloat &&
                  c->reflection.capture->GetViewDimension() == RHITextureDimension::ECube &&
                  c->reflection.capture->GetNumLayers() == 6);
            CHECK(c->reflection.capture->bytes == capture->bytes);
        };
        checkReflection(reopened);
        CHECK(reopened.probeRegions == scene.probeRegions && reopened.ProbeGridMatches() && reopened.probes.field);
        CHECK(reopened.probes.field->probes[3].rgb[0] == 0x3800);
        auto savedSettings = reopened.probes;
        savedSettings.field = probes;
        CHECK(savedSettings == settings);
        // A copy of the source has no local bake. Save As explicitly carries the current field.
        auto secondDoc = authored + ".copy.fndoc";
        CHECK(SDL_SaveFile(secondDoc.c_str(), source.data(), source.size()));
        SceneData copy;
        CHECK_MSG(LoadDocumentFile(secondDoc.c_str(), copy, error), "{}", error);
        CHECK(!copy.probes.field && copy.probeRegions == scene.probeRegions);
        CHECK_MSG(SaveDocumentFile(secondDoc.c_str(), history.Current(), error), "{}", error);
        CHECK_MSG(LoadDocumentFile(secondDoc.c_str(), copy, error), "{}", error);
        CHECK(copy.ProbeGridMatches());
        SceneData unbaked;
        CHECK(DecodeDocument(history.Current(), unbaked));
        unbaked.probes.field.reset();
        DocumentHistory cleared;
        cleared.Reset(unbaked);
        CHECK_MSG(SaveDocumentFile(secondDoc.c_str(), cleared.Current(), error), "{}", error);
        CHECK(ReadSceneSource(secondDoc) == source);
        CHECK_MSG(LoadDocumentFile(secondDoc.c_str(), copy, error), "{}", error);
        CHECK(!copy.probes.field && copy.probeIssue.empty());
        CHECK_MSG(LoadDocumentFile(authored.c_str(), copy, error), "{}", error);
        CHECK(copy.ProbeGridMatches());
        CHECK(SDL_RemovePath(secondDoc.c_str()));
        scene.probeRegions.clear();
        scene.probes.field.reset();
        CHECK(history.Commit(scene, "Clear probes", Fields(Section::Settings)));
        CHECK(ApplyPropertyEdit(scene, *history.Step(false), false) && scene.probeRegions.size() == 3 &&
              scene.probes.field == probes);
        history.Accept(false);
        scene.nodes[probeNode].rest.position.x += .25f;
        CHECK(scene.ProbeLayout().grid == probes->grid);
        CHECK(history.Commit(scene, "Move volume", Fields(Section::Nodes)));
        CHECK(!CookDesktopScene(path.c_str(), history.Current(), error) && error.find("stale") != String::npos);
        CHECK_MSG(SaveDocumentFile(authored.c_str(), history.Current(), error), "{}", error);
        CHECK_MSG(LoadDocumentFile(authored.c_str(), copy, error), "{}", error);
        CHECK(!copy.probes.field && !copy.probeIssue.empty());
        scene.nodes[probeNode].rest.position.x -= .25f;
        CHECK(history.Commit(scene, "Restore volume", Fields(Section::Nodes)));
        auto& localReflection =
            std::ranges::find(scene.components, "ReflectionProbe", &ScriptComponent::type)->reflection;
        localReflection.offset.x += 1;
        CHECK(history.Commit(scene, "Move reflection capture", Fields(Section::Components)));
        CHECK(!CookDesktopScene(path.c_str(), history.Current(), error) && error.find("moved") != String::npos);
        localReflection.offset.x -= 1;
        CHECK(history.Commit(scene, "Restore reflection capture", Fields(Section::Components)));
        auto originalPower = scene.environmentPower;
        scene.environmentPower += 1;
        CHECK(history.Commit(scene, "Change fixed sky", Fields(Section::Settings)));
        CHECK(!CookDesktopScene(path.c_str(), history.Current(), error) && error.find("stale") != String::npos);
        scene.environmentPower = originalPower;
        CHECK(history.Commit(scene, "Restore sky", Fields(Section::Settings)));
        scene.components.push_back(
            {.owner = scene.nodes[1].documentID,
             .type = "test.cue",
             .fields = Vector<ScriptField>(
                 {{.name = "lamp", .type = ScriptFieldType::Light, .target = scene.lights[0].documentID}},
                 GLOBAL_ALLOC)});
        CHECK(history.Commit(scene, "Bind cue", Fields(Section::Components)));
        auto checkpoint = history.Step(false);
        CHECK_MSG(CookDesktopScene(path.c_str(), history.Current(), error), "{}", error);
        SceneData loaded;
        CHECK_MSG(LoadCookedScene(path.c_str(), loaded, error), "{}", error);
        CHECK(loaded.materials[0].baseColorFactor.w == .75f && loaded.materials[0].transmissionFactor == .4f &&
              loaded.materials[0].alphaMode == GSAlphaMode::Discard && loaded.textures[1].opaqueAlpha &&
              loaded.materials[0].alphaCutoff == .625f && loaded.materials[0].unlit == 1);
        CHECK(loaded.probeRegions.empty() && loaded.probes.field &&
              loaded.probes.field->probes[3].rgb[0] == 0x3800 && loaded.probes.field->validity[0] == 0xbfu &&
              loaded.probes.field->cellVisibility == probes->cellVisibility &&
              loaded.probes.field->samplePositions == probes->samplePositions &&
              loaded.probes.field->layoutHash == probes->layoutHash);
        CHECK(history.Modified() && history.Step(false) == checkpoint &&
              color->GetFormat() == RHIResourceFormat::R8G8B8A8Srgb);
        CHECK(loaded.nodes[1].documentID == scene.nodes[1].documentID && loaded.nodes[1].tag == "test.rig");
        CHECK(loaded.tracks[0].strips[0].documentID == scene.tracks[0].strips[0].documentID);
        auto cue = std::ranges::find(loaded.components, "test.cue", &ScriptComponent::type);
        CHECK(cue != loaded.components.end() && cue->owner == loaded.nodes[1].documentID && cue->fields.size() == 1 &&
              cue->fields[0].target == loaded.lights[0].documentID);
        CHECK(loaded.textures[0].image->bytes == scene.textures[0].image->bytes);
        auto image = loaded.textures[2].image;
        CHECK(image == loaded.textures[3].image && image->GetFormat() == RHIResourceFormat::Bc7Srgb);
        CHECK(image->GetNumMips() == color->GetNumMips() && image->bytes.size() == 96);
        checkReflection(loaded);
        auto& g = *loaded.meshes[0].cooked;
        CHECK(g.mesh.topology && g.mesh.topology->Count(MeshShell::Open) == 1 &&
              g.mesh.topology->boundaryEdges == 3 && g.mesh.topology->Shell(0) == MeshShell::Open);
        CHECK(g.mesh.uv1.count == g.mesh.vertexCount && g.mesh.uv1.stride == sizeof(uint32_t));
        auto& rigid = *loaded.meshes[0].source;
        CHECK(rigid.lightmapUV.size() == 3);
        for (size_t i = 0; i < rigid.vertices.size(); ++i)
            CHECK(rigid.lightmapUV[i] == float2(rigid.vertices[i].position));
        CHECK(g.mesh.vertexCount == 3 && g.mesh.lods.at(0).indexCount == 3 && g.mesh.dagMeshlets.count == 1);
        CHECK(loaded.meshes[1].source->weights == skinned->weights && !loaded.meshes[1].cooked);
        CHECK(loaded.meshes[2].cooked->curve.vertices.count == 8 && loaded.meshes[2].cooked->curve.indices.count == 12);
        CHECK(loaded.meshes[2].source->curve->leaves[0].p1 == curve->leaves[0].p1);
        CHECK(image->bytes.Backing() && g.backing);
        CHECK(!AssetBytes::Open(Format("{}.missing", path)));
        auto mipRef = SerializedFromTexture(*image).GetSubresourceBlob(0, 1);
        auto deferred = image->BlobReader();
        auto mip = std::as_const(*image).GetSubresource(1);
        CHECK(deferred.StoredBytes(mipRef).data() == mip.data());
        Vector<uint8_t> expected(mip.begin(), mip.end(), GLOBAL_ALLOC);
        FTexture edited = *image;
        edited.GetSubresource(1)[0] ^= 255;
        CHECK(edited.GetSubresource(1)[0] != mip.front() && !edited.bytes.Backing());
        size_t size{}, secondSize{};
        UniquePtr<void, decltype(&SDL_free)> first(SDL_LoadFile(path.c_str(), &size), &SDL_free);
        CHECK(first && size > 16 && !std::memcmp(first.get(), "FSCN", 4));
        CHECK(CookDesktopScene(path.c_str(), history.Current(), error));
        UniquePtr<void, decltype(&SDL_free)> second(SDL_LoadFile(path.c_str(), &secondSize), &SDL_free);
        CHECK(second && secondSize == size && !std::memcmp(first.get(), second.get(), size));
        auto original = loaded.meshes[0].source;
        CHECK(SDL_SaveFile(path.c_str(), first.get(), size - 1));
        CHECK(!LoadCookedScene(path.c_str(), loaded, error) && loaded.meshes[0].source == original);
        auto* header = static_cast<uint8_t*>(first.get());
        --header[4];
        CHECK(SDL_SaveFile(path.c_str(), first.get(), size));
        CHECK(!LoadCookedScene(path.c_str(), loaded, error) && error.find("version") != String::npos);
        ++header[4];
        header[8] ^= 1;
        CHECK(SDL_SaveFile(path.c_str(), first.get(), size));
        CHECK(!LoadCookedScene(path.c_str(), loaded, error) && error.find("profile") != String::npos);
        CHECK(deferred.backing);
        original.reset();
        image.reset();
        loaded = {};
        CHECK(SDL_RemovePath(path.c_str()));
        Vector<uint8_t> delayed(expected.size(), GLOBAL_ALLOC);
        CHECK(deferred.ReadBytes(mipRef, delayed.data(), delayed.size(), GLOBAL_ALLOC) && delayed == expected);
        CHECK_MSG(SaveDocumentFile(authored.c_str(), history.Current(), error), "{}", error);
        reopened.probes.field.reset();
        CHECK(SDL_RemovePath(cached.c_str()));
        CHECK_MSG(LoadDocumentFile(authored.c_str(), copy, error), "{}", error);
        CHECK(!copy.probes.field && !copy.probeIssue.empty() && copy.probeRegions.size() == 3);
        CHECK(SDL_RemovePath(authored.c_str()));
    }

    void CheckLightmapPersistence(char const* dir)
    {
        auto scene = Fixture();
        // Use a non-UV1 mesh so cooking exercises automatic mesh-local UV1 unwrap.
        auto quad = ConstructShared<Asset::Mesh>(GLOBAL_ALLOC);
        quad->vertices = {
            {{-1, -1, 0}, {0, 0, 1}, {1, 0, 0}, 1, {0, 0}},
            {{1, -1, 0}, {0, 0, 1}, {1, 0, 0}, 1, {1, 0}},
            {{1, 1, 0}, {0, 0, 1}, {1, 0, 0}, 1, {1, 1}},
            {{-1, 1, 0}, {0, 0, 1}, {1, 0, 0}, 1, {0, 1}},
        };
        quad->indices = {0, 1, 2, 0, 2, 3};
        scene.meshes[0].source = quad;

        auto field = ConstructShared<FLightmap>(GLOBAL_ALLOC);
        field->size = 16;
        field->samples = 512;
        field->bounces = 2;
        field->meshLocal = true;
        field->bindings.push_back({.instance = 0, .primitive = 0, .scale = {.75f, .75f}, .offset = {.125f, .125f}});
        field->texels.resize(16 * 16);
        float4 planes[] = {float4(1.5f, 1.f, .5f, 0), float4(.1f, 0, 0, .4f), float4(0, -.2f, 0, .3f),
                           float4(0, 0, .3f, .2f)};
        for (auto& t : field->texels)
            CHECK(t.Pack(planes));
        CHECK(field->Valid());

        DocumentHistory history;
        history.Reset(scene);

        scene.lightmap.enabled = true;
        scene.lightmap.size = 16;
        scene.lightmap.samples = 512;
        scene.lightmap.bounces = 2;
        scene.lightmap.adaptiveTraining = false;
        scene.lightmap.adaptiveGather = true;
        scene.lightmap.settings.surfaceCache = true;
        scene.lightmap.settings.trainingSamples = 128;
        scene.lightmap.settings.targetCacheRSE = .04f;
        scene.lightmap.settings.cellSize = .5f;
        scene.lightmap.settings.guidedGather = true;
        scene.lightmap.settings.guideFeedback = false;
        scene.lightmap.settings.minSamples = 128;
        scene.lightmap.settings.targetGatherRSE = .02f;
        scene.lightmap.settings.absoluteError = 1e-4f;
        scene.lightmap.field = field;
        scene.lightmap.sceneHash = scene.LightmapSourceHash(*field);
        CHECK(scene.MatchesLightmapSource(*field, scene.lightmap.sceneHash));
        CHECK(history.Commit(scene, "Bake Lightmap", Fields(Section::Settings)));
        CHECK(history.Step(false)->NeedsProbeSourceCheck(scene));

        // Undo and Redo via fast in-place property edit.
        CHECK(ApplyPropertyEdit(scene, *history.Step(false), false));
        history.Accept(false);
        CHECK(!scene.lightmap.enabled && !scene.lightmap.field);
        CHECK(ApplyPropertyEdit(scene, *history.Step(true), true));
        history.Accept(true);
        CHECK(scene.lightmap.enabled && scene.lightmap.field == field);

        // The cache retains the lightmap's source hash and its texels.
        Vector<uint8_t> encoded(GLOBAL_ALLOC);
        CHECK(EncodeLightmap(*field, encoded));
        String docPath = Format("{}/lm-{}.fndoc", dir, SDL_GetTicksNS());
        auto cachePath = CachedBake(dir, encoded, ".flm");
        String cookedPath = Format("{}/lm-{}.fscn", dir, SDL_GetTicksNS());
        String error;
        CHECK_MSG(SaveDocumentFile(docPath.c_str(), history.Current(), error), "{}", error);
        CHECK(AssetBytes::Open(cachePath));
        auto source = ReadSceneSource(docPath);
        CHECK(source.find(".flm") == String::npos && source.find("sceneHash") == String::npos);

        SceneData reopened;
        CHECK_MSG(LoadDocumentFile(docPath.c_str(), reopened, error), "{}", error);
        CHECK(reopened.lightmap.enabled && reopened.lightmap.field && reopened.lightmapIssue.empty() &&
              reopened.lightmap.size == 16 && reopened.lightmap.samples == 512 && reopened.lightmap.bounces == 2 &&
              !reopened.lightmap.adaptiveTraining && reopened.lightmap.adaptiveGather &&
              reopened.lightmap.settings == scene.lightmap.settings &&
              reopened.lightmap.sceneHash == scene.lightmap.sceneHash &&
              reopened.lightmap.field->bindings == field->bindings &&
              reopened.lightmap.field->texels[7].dc == field->texels[7].dc);

        // Stale checks reject cooking when a GI contributor moves or lighting changes, and recover when restored.
        int receiver = scene.instances.front().node;
        scene.nodes[receiver].rest.position.x += 1.f;
        CHECK(history.CommitTransforms(scene, "Move Receiver", {&receiver, 1}));
        CHECK(history.Step(false)->NeedsProbeSourceCheck(scene));
        CHECK(!scene.MatchesLightmapSource(*scene.lightmap.field, scene.lightmap.sceneHash));
        CHECK(!CookDesktopScene(cookedPath.c_str(), history.Current(), error) && error.find("stale") != String::npos);
        CHECK(ApplyPropertyEdit(scene, *history.Step(false), false));
        history.Accept(false);
        CHECK(scene.MatchesLightmapSource(*scene.lightmap.field, scene.lightmap.sceneHash));

        scene.lights[0].intensityScale = 2.f;
        CHECK(history.Commit(scene, "Brighten Light", Fields(Section::Lights)));
        CHECK(!CookDesktopScene(cookedPath.c_str(), history.Current(), error) && error.find("stale") != String::npos);
        CHECK_MSG(SaveDocumentFile(docPath.c_str(), history.Current(), error), "{}", error);
        CHECK_MSG(LoadDocumentFile(docPath.c_str(), reopened, error), "{}", error);
        CHECK(!reopened.lightmap.field && !reopened.lightmapIssue.empty());
        CHECK(ApplyPropertyEdit(scene, *history.Step(false), false));
        history.Accept(false);
        CHECK_MSG(SaveDocumentFile(docPath.c_str(), history.Current(), error), "{}", error);
        CHECK(ReadSceneSource(docPath) == source);

        // Cook .fscn and verify unwrapped UV1 receiver geometry + embedded lightmap round-trip.
        CHECK_MSG(CookDesktopScene(cookedPath.c_str(), history.Current(), error), "{}", error);
        SceneData runtime;
        CHECK_MSG(LoadCookedScene(cookedPath.c_str(), runtime, error), "{}", error);
        CHECK(runtime.lightmap.enabled && runtime.lightmap.field &&
              runtime.lightmap.field->meshLocal && runtime.lightmap.field->size == 16 &&
              runtime.lightmap.field->bindings == field->bindings &&
              runtime.lightmap.field->texels[7].dc == field->texels[7].dc &&
              runtime.meshes[0].lightmapCooked && runtime.meshes[0].cooked &&
              runtime.meshes[0].cooked->mesh.uv1.count == runtime.meshes[0].cooked->mesh.vertexCount &&
              runtime.meshes[0].source->lightmapUV.size() == runtime.meshes[0].source->vertices.size());

        // Losing a lightmap must not discard the same document's independent probe field.
        auto& box = scene.probeRegions.emplace_back();
        box.grid = {{0, 0, 0}, {2, 2, 2}};
        scene.CreateProbeOwner(box);
        auto layout = scene.ProbeLayout();
        auto probes = ConstructShared<FProbeVolume>(GLOBAL_ALLOC);
        probes->grid = layout.grid;
        CHECK(probes->SetFullCoverage());
        probes->layoutHash = layout.hash;
        probes->probes.resize(layout.grid.Size());
        probes->sourceHash = scene.ProbeSourceHash(*probes);
        scene.probes.field = probes;
        history.Reset(scene);
        CHECK_MSG(SaveDocumentFile(docPath.c_str(), history.Current(), error), "{}", error);
        CHECK(SDL_SaveFile(cachePath.c_str(), "bad", 3));
        SceneData broken;
        CHECK_MSG(LoadDocumentFile(docPath.c_str(), broken, error), "{}", error);
        CHECK(!broken.lightmap.field && broken.lightmap.enabled && !broken.lightmapIssue.empty() &&
              broken.ProbeGridMatches());
        CHECK_MSG(SaveDocumentFile(docPath.c_str(), history.Current(), error), "{}", error);
        CHECK_MSG(LoadDocumentFile(docPath.c_str(), broken, error), "{}", error);
        CHECK(broken.lightmap.field && broken.lightmapIssue.empty() && broken.ProbeGridMatches());
        CHECK(SDL_RemovePath(cachePath.c_str()));
        SceneData editable;
        SharedPtr<ProjectLibrary> openedLib;
        CHECK_MSG(LoadEditorProject(docPath.c_str(), editable, error, openedLib, nullptr, std::atomic_bool{}), "{}", error);
        CHECK(editable.lightmap.enabled && !editable.lightmap.field && !editable.lightmapIssue.empty() &&
              editable.ProbeGridMatches());
        openedLib.reset();
        editable = {};
        broken = {};
        std::error_code ec;
        std::filesystem::remove_all(std::filesystem::u8path(dir) / "Library", ec);
        CHECK(!ec);
        CHECK_MSG(LoadDocumentFile(docPath.c_str(), broken, error), "{}", error);
        CHECK(!broken.lightmap.field && broken.lightmapIssue.empty() && broken.lightmap.enabled &&
              broken.lightmap.settings == scene.lightmap.settings);
        CHECK(!broken.probes.field && broken.probeIssue.empty() && broken.probeRegions == scene.probeRegions);
        CHECK(SDL_RemovePath(docPath.c_str()));
        CHECK(SDL_RemovePath(cookedPath.c_str()));
    }
} // namespace

int main(int argc, char** argv)
{
    if (argc != 2)
        return 2;
    CheckHierarchySelection();
    CheckProbeTopology();
    CheckSparseProbeGrid();
    CheckProbeNodes();
    CheckReflectionFit();
    CheckProbeSourceEdits();
    CheckGIContributors();
    CheckBakeAssetHashes();
    CheckTransformHistory();
    CheckMoveToView();
    CheckBatchActions();
    CheckInstanceTransforms();
    CheckViewportPlacement();
    // Cache eviction must only touch the private project created by this run.
    {
        auto folder = Format("{}/baked-{}", argv[1], SDL_GetTicksNS());
        auto root = std::filesystem::u8path(folder.c_str());
        std::error_code ec;
        CHECK(std::filesystem::create_directory(root, ec));
        CheckDesktopCook(folder.c_str());
        CheckLightmapPersistence(folder.c_str());
        std::filesystem::remove_all(root, ec);
        CHECK(!ec);
    }
    CheckCameraProjections();
    CheckSceneCameraProjection(argv[1]);
    CheckRenderSettings(argv[1]);
    CheckArmatures(argv[1]);
    CheckShapeKeys(argv[1]);
    auto s = Fixture();
    DocumentHistory h;
    h.Reset(s);
    auto id = s.nodes[1].documentID;
    auto stripID = s.tracks[0].strips[0].documentID;
    Vector<ChangeOrigin> events(GLOBAL_ALLOC);
    h.changed = [&](DocumentEdit const&, ChangeOrigin origin) { events.push_back(origin); };
    // An arbitrary number of previews produces one saved edit. Evaluated poses are not authored fields.
    for (int i = 0; i <= 10; ++i)
        s.nodes[1].rest.position.x = float(i);
    s.Evaluate(.5f);
    CHECK(h.CommitTransforms(s, "Move Light", {&s.lights[0].node, 1}));
    CHECK(h.Step(false)->changes.size() == 1 && h.Step(false)->changes.front().before->id == id);
    CHECK(!h.Commit(s, "No change", allFields));
    auto move = [&](bool redo)
    {
        if (!ApplyPropertyEdit(s, *h.Step(redo), redo))
        {
            SceneData restored;
            CHECK(DecodeDocument(h.Destination(redo), restored));
            s = std::move(restored);
        }
        h.Accept(redo);
    };
    move(false);
    CHECK(!h.Modified() && s.nodes[1].rest.position.x == 0);
    s.Evaluate(.8f);
    CHECK(!h.Commit(s, "Preview", allFields) && h.Step(true));
    move(true);
    CHECK(s.nodes[1].rest.position.x == 10 && s.nodes[1].documentID == id);
    CHECK(events.size() == 3 && events[1] == ChangeOrigin::Undo && events[2] == ChangeOrigin::Redo);
    s.nodes.push_back({.name = "New parent", .rest = {.position = {2, 0, 0}}});
    s.order.push_back(2);
    CHECK(h.Commit(s, "Add Parent", allFields));
    s.Evaluate(.5f);
    auto worldBefore = s.nodes[0].world;
    auto offsetBefore = s.nodes[0].animationTranslationOffset;
    CHECK(!s.Reparent(0, 1));
    CHECK(!h.Commit(s, "Invalid reparent", allFields));
    CHECK(s.Reparent(0, 2));
    CHECK(h.Commit(s, "Reparent Subtree", Fields(Section::Order) | Fields(Section::Nodes)));
    s.Evaluate(.5f);
    auto offsetAfter = s.nodes[0].animationTranslationOffset;
    CHECK(offsetAfter != offsetBefore && s.nodes[0].world == worldBefore);
    move(false);
    s.Evaluate(.5f);
    CHECK(s.order[0] == 0 && s.nodes[0].parent == -1 && s.nodes[0].animationTranslationOffset == offsetBefore);
    move(true);
    s.Evaluate(.5f);
    CHECK(s.order[0] == 2 && s.nodes[0].parent == 2 && s.nodes[0].animationTranslationOffset == offsetAfter);
    CHECK(s.nodes[0].world == worldBefore && s.nodes[1].documentID == id);
    move(false);
    move(false);
    s.materials[0].roughnessFactor = .25f;
    s.materials[0].metallicFactor = .75f;
    CHECK(h.Commit(s, "Apply Material Preset", Fields(Section::Materials)));
    CHECK(h.Step(false)->changes.front().fields.size() == 2);
    move(false);
    CHECK(s.materials[0].roughnessFactor == 0 && s.materials[0].metallicFactor == 0);
    move(true);
    CHECK(s.materials[0].roughnessFactor == .25f && s.materials[0].metallicFactor == .75f);
    GSUVTransform mapping{.offset = {-.5f, .5f}, .scale = {8, 4}, .rotation = .75f};
    s.materials[0].baseColorUV = mapping;
    CHECK(h.Commit(s, "Edit UV Transform", Fields(Section::Materials)));
    CHECK(h.Step(false)->changes.front().fields == Vector<StringView>({"baseColorUV"}, GLOBAL_ALLOC));
    move(false);
    CHECK(s.materials[0].baseColorUV == GSUVTransform{});
    move(true);
    CHECK(s.materials[0].baseColorUV == mapping);
    {
        // Older binary material rows ended before the two optional field presence bytes.
        auto legacy = h.Current();
        auto& row = legacy[size_t(Section::Materials)].front();
        auto old = ConstructShared<DocumentRow>(GLOBAL_ALLOC, *row);
        old->values.resize(old->values.size() - 2);
        row = old;
        SceneData restored;
        CHECK(DecodeDocument(legacy, restored));
        CHECK(restored.materials[0].baseColorUV == mapping && restored.materials[0].alphaCutoff == .5f &&
              restored.materials[0].unlit == 0);
    }
    s.materials[0].alphaMode = GSAlphaMode::Additive;
    s.materials[0].unlit = 1;
    CHECK(h.Commit(s, "Edit additive material", Fields(Section::Materials)));
    move(false);
    CHECK(s.materials[0].alphaMode == GSAlphaMode::Stochastic && !s.materials[0].unlit);
    move(true);
    CHECK(s.materials[0].alphaMode == GSAlphaMode::Additive && s.materials[0].unlit);
    CHECK(s.environmentUseShadow);
    SceneLight newLight{};
    for (uint32_t type = kGSLightTypeDirectional; type <= kGSLightTypeRect; ++type)
    {
        newLight.SetType(type);
        CHECK(newLight.light.flags & to_integer(GSLightFlagsBits::UseShadow));
    }
    s.environmentUseShadow = false;
    s.environmentSunMode = EnvironmentSunMode::Manual;
    s.environmentSunThreshold = 37;
    s.environmentSunAngle = 2.5f;
    s.probeSunSource = ProbeSunSource::HDRI;
    CHECK(h.Commit(s, "Disable sky shadows", Fields(Section::Settings)));
    move(false);
    CHECK(s.environmentUseShadow);
    move(true);
    CHECK(!s.environmentUseShadow);
    h.MarkSaved();
    String path = Format("{}/history-{}.fndoc", argv[1], SDL_GetTicksNS()), error;
    CHECK_MSG(SaveDocumentFile(path.c_str(), h.Current(), error), "{}", error);
    Vector<GeometryHandle> geo(GLOBAL_ALLOC);
    Vector<TextureHandle> textures(GLOBAL_ALLOC);
    s.DeleteSubtree(0, geo, textures);
    CHECK(h.Commit(s, "Delete Subtree", allFields) && s.order.empty());
    move(false);
    CHECK(!h.Modified() && s.order.size() == 2 && s.lights[0].node == 1 && s.clips[0].channels[0].node == 0);
    CHECK(s.meshes[0].source->indices.size() == 3 && s.tracks[0].strips[0].documentID == stripID);
    s.lights[0].light.power = 99;
    CHECK(h.Commit(s, "Edit Light", Fields(Section::Lights)) && !h.Step(true));
    CHECK(h.Step(false)->changes.front().fields == Vector<StringView>({"power"}, GLOBAL_ALLOC));
    CHECK(!SaveDocumentFile(Format("{}/no-such-folder/scene.fndoc", path).c_str(), h.Current(), error));
    SceneData disk;
    CHECK_MSG(LoadDocumentFile(path.c_str(), disk, error), "{}", error);
    CHECK(disk.nodes[1].documentID == id && disk.lights[0].light.power == 20);
    CHECK(disk.probeSunSource == ProbeSunSource::HDRI);
    CHECK(disk.environmentSunMode == EnvironmentSunMode::Manual && disk.environmentSunThreshold == 37 &&
          disk.environmentSunAngle == 2.5f);
    CHECK(!disk.environmentUseShadow && !(disk.lights[0].light.flags & to_integer(GSLightFlagsBits::UseShadow)));
    CHECK(disk.meshes[0].source->indices == s.meshes[0].source->indices && disk.cameras[0].projection == 4);
    CHECK(disk.textures[0].documentID != disk.textures[1].documentID);
    CHECK(disk.materials[0].baseColorTexture == 1 && disk.textures[0].image == disk.textures[1].image);
    CHECK(disk.materials[0].baseColorUV == mapping && disk.materials[0].normalUV == GSUVTransform{});
    CHECK(disk.materials[0].alphaMode == GSAlphaMode::Additive && disk.materials[0].unlit);
    CHECK(disk.textures[0].image->bytes == s.textures[0].image->bytes);
    h.Reset(disk);
    CHECK(!h.Modified() && !h.Step(false) && !h.Step(true));
    CHECK(disk.components.size() == 1 && disk.components[0].type == "Timeline" &&
          disk.tracks[0].sequence == disk.components[0].timeline.sequence);
    auto replacement = path + ".tmp";
    CHECK(SDL_SaveFile(replacement.c_str(), "bad", 3));
    CHECK(!Platform::ReplaceFileGeneration(replacement, path));
    CHECK(!LoadDocumentFile(path.c_str(), disk, error) && disk.nodes.size() == 2);
    char const handAuthored[] =
        R"({"format":"Foundation Scene","version":1,"nodes":[{"id":7,"name":"Hand edited","position":[1,2,3]}]})";
    CHECK(SDL_SaveFile(path.c_str(), handAuthored, sizeof(handAuthored) - 1));
    CHECK_MSG(LoadDocumentFile(path.c_str(), disk, error), "{}", error);
    CHECK(disk.nodes.size() == 1 && disk.nodes[0].documentID == 7 && disk.nodes[0].rest.position == float3(1, 2, 3));
    CHECK(disk.environmentUseShadow && disk.environmentSunMode == EnvironmentSunMode::Off);
    for (const char* malformed :
         {"{", "{}", R"({"format":"Foundation Scene","version":1,"nodes":[{"id":7,"scale":[1]}]})",
          R"({"format":"Foundation Scene","version":1,"materials":[{"id":8,"normalUV":[1,2]}]})",
          R"({"format":"Foundation Scene","version":1,"materials":[{"id":8,"baseColorUV":{"scale":[2]}}]})"})
    {
        CHECK(SDL_SaveFile(path.c_str(), malformed, std::strlen(malformed)));
        CHECK(!LoadDocumentFile(path.c_str(), disk, error) && !error.empty() && disk.nodes.size() == 1);
    }
    SDL_RemovePath(path.c_str());
    std::puts("Document history, notifications, identity, branching and save/open passed.");
}
