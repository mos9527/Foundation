#include <SDL3/SDL.h>
#include <fstream>
#include <Core/Hash.hpp>
#include <nlohmann/json.hpp>
#include <utility>
#include "CameraSettings.hpp"
#include "DocumentTransfer.hpp"
#include "ProjectLibrary.hpp"

namespace Editor
{
    using namespace DocumentIO;
    namespace
    {
        using Json = nlohmann::ordered_json;
        using JsonString = Json::string_t;
        constexpr char const* sections[] = {"settings", "order",  "nodes",     "skins",     "materials",
                                            "textures", "meshes", "instances", "volumes",   "cameras",
                                            "lights",   "clips",  "tracks",    "components"};
        static_assert(std::size(sections) == size_t(Section::Count));

        String Hex(Span<const uint8_t> bytes);
        void Unhex(Json const& j, Writer& w);

        template <bool reading>
        struct Archive
        {
            static constexpr bool loading = reading;
            Json* current;
            int sourceIndex{};
            void value(Json& j, GSUVTransform& uv)
            {
                if (reading && !j.is_object())
                    throw std::runtime_error("expected UV transform object");
                Archive fields{&j};
                fields.named("offset,scale,rotation", uv.offset, uv.scale, uv.rotation);
            }
            template <class T, size_t N>
            void value(Json& j, Array<T, N>& v)
            {
                if constexpr (reading)
                {
                    if (!j.is_array() || j.size() != N)
                        throw std::runtime_error("invalid array size");
                }
                else
                    j = Json::array();
                for (size_t i = 0; i < N; ++i)
                    value(j[i], v[i]);
            }
            template <class T>
            void value(Json& j, T& v)
            {
                if constexpr (std::is_same_v<T, String>)
                {
                    if constexpr (reading)
                    {
                        auto& str = j.get_ref<JsonString const&>();
                        if (str.find('\0') != str.npos)
                            throw std::runtime_error("NUL in scene string");
                        v.assign(str.data(), str.size());
                    }
                    else
                        j = v.c_str();
                }
                else if constexpr (std::is_same_v<T, ScriptFieldType>)
                {
                    if constexpr (reading)
                    {
                        auto const& str = j.get_ref<JsonString const&>();
                        auto it = std::ranges::find(scriptFieldTypes, StringView(str.data(), str.size()));
                        if (it == std::end(scriptFieldTypes))
                            throw std::runtime_error("unknown component field type");
                        v = ScriptFieldType(it - scriptFieldTypes);
                    }
                    else
                        j = scriptFieldTypes[size_t(v)];
                }
                else if constexpr (std::is_same_v<T, Pipeline>)
                {
                    constexpr const char* names[] = {"raster", "ppt", "rtpt"};
                    if constexpr (reading)
                    {
                        auto const& str = j.get_ref<JsonString const&>();
                        auto it = std::ranges::find(names, StringView(str.data(), str.size()));
                        if (it == std::end(names))
                            throw std::runtime_error("expected renderer raster, ppt or rtpt");
                        v = Pipeline(it - names);
                    }
                    else
                        j = names[int(v)];
                }
                else if constexpr (std::is_enum_v<T>)
                {
                    auto n = static_cast<std::underlying_type_t<T>>(v);
                    value(j, n);
                    if constexpr (reading)
                        v = T(n);
                }
                else if constexpr (std::is_arithmetic_v<T>)
                {
                    if constexpr (reading)
                    {
                        if constexpr (std::is_integral_v<T> && !std::is_same_v<T, bool>)
                        {
                            if (!j.is_number_integer() ||
                                !(j.is_number_unsigned() ? std::in_range<T>(j.get<uint64_t>())
                                                         : std::in_range<T>(j.get<int64_t>())))
                                throw std::runtime_error("integer out of range");
                        }
                        v = j.get<T>();
                        if constexpr (std::is_floating_point_v<T>)
                            if (!std::isfinite(v))
                                throw std::runtime_error("non-finite scene value");
                    }
                    else
                        j = v;
                }
                else
                {
                    if constexpr (reading)
                    {
                        if (!j.is_array() || j.size() != size_t(v.length()))
                            throw std::runtime_error("invalid vector size");
                    }
                    else
                        j = Json::array();
                    for (int i = 0; i < v.length(); ++i)
                        value(j[i], v[i]);
                }
            }
            template <class T>
            void operator()(T& v)
            {
                value(*current, v);
            }
            // Keep embedded binary data compact, like mesh and image resources.
            void array(Vector<uint8_t>& bytes)
            {
                if constexpr (reading)
                {
                    bytes.clear();
                    Writer w{bytes};
                    Unhex(*current, w);
                }
                else
                    *current = Hex(bytes).c_str();
            }
            template <class T>
            void array(T& v)
            {
                if constexpr (reading)
                {
                    if (!current->is_array())
                        throw std::runtime_error("expected an array");
                    v.resize(current->size());
                }
                else
                    *current = Json::array();
                for (size_t i = 0; i < v.size(); ++i)
                    value((*current)[i], v[i]);
            }
            template <class T, class F>
            void list(T& v, F fn)
            {
                auto* parent = current;
                if constexpr (reading)
                {
                    if (!parent->is_array())
                        throw std::runtime_error("expected a list");
                    v.resize(parent->size());
                }
                else
                    *parent = Json::array();
                for (size_t i = 0; i < v.size(); ++i)
                {
                    current = &(*parent)[i];
                    fn(v[i]);
                }
                current = parent;
            }
            template <class F>
            void group(StringView key, F fn)
            {
                auto* parent = current;
                JsonString name(key);
                if constexpr (reading)
                    if (!parent->contains(name))
                        return;
                current = &(*parent)[name];
                fn();
                current = parent;
            }
            template <class... T>
            void named(StringView names, T&... values)
            {
                auto one = [&](auto& v)
                {
                    auto comma = names.find(',');
                    auto key = names.substr(0, comma);
                    if (comma != names.npos)
                        names.remove_prefix(comma + 1);
                    key.remove_prefix(key.find_first_not_of(' '));
                    key.remove_prefix(key.rfind('.') == key.npos ? 0 : key.rfind('.') + 1);
                    group(key, [&] { value(*current, v); });
                };
                (one(values), ...);
            }
            template <class... T>
            void source(String& id, T&... extra)
            {
                auto key = sourceIndex++ ? "part" : "asset";
                if constexpr (!reading)
                    if (id.empty())
                        return;
                group(key, [&] { value(*current, id); });
                // Resource metadata stays editable alongside the asset reference.
                if constexpr (sizeof...(extra) == 2)
                    named("part,revision", extra...);
                if constexpr (sizeof...(extra) == 1)
                    named("revision", extra...);
            }
        };

        // Share the field list between editable JSON and the in-memory history snapshot.
        // Never copy whole GPU structs: config has pointers and the UBO changes every frame.
        template <class A, class View, class Streaming>
        void RenderFields(A& a, View& v, Streaming& streaming)
        {
            auto& c = v.config;
            auto& u = v.ubo;
            auto group = [&](const char* name, auto fn)
            {
                a.group(name, [&]
                {
                    if constexpr (std::is_same_v<A, Archive<true>>)
                        if (!a.current->is_object())
                            throw std::runtime_error("expected render settings object");
                    fn();
                });
            };
#define VALUES(...) a.named(#__VA_ARGS__, __VA_ARGS__)
            if constexpr (A::loading)
                a.named("renderer", v.pipeline);
            else
            {
                auto pipeline = v.documentPipeline.value_or(v.pipeline);
                a.named("renderer", pipeline);
            }
            VALUES(v.resolutionPreset, v.resolutionPercent, v.enableFSR);
            VALUES(v.blasLODError);
            a.named("materialFlags", c.materialFlags.value);
            group("fog", [&] { VALUES(c.fogRenderScalePercent, u.fogViewSteps, u.fogShadowSteps, u.ptFogShadowSamples); });
            group("froxel", [&]
            {
                VALUES(c.froxel.enabled, c.froxel.tileSize, c.froxel.slices, c.froxel.range, c.froxel.startDistance,
                       c.froxel.budgetMiB, c.froxel.depthDistributionScale, c.froxel.depthCull,
                       c.froxel.temporal, c.froxel.historyWeight, c.froxel.historyMissSamples, c.froxel.cubic,
                       c.froxel.lighting, c.froxel.probeLighting);
            });
            group("raster", [&]
            {
                if constexpr (std::is_same_v<A, Archive<true>>)
                {
                    // A legacy disabled denoiser stays Raw. Let Auto replace the old
                    // default, and retain an explicitly selected direct reconstruction.
                    if (!a.current->contains("rasterDenoiser"))
                    {
                        const bool enabled = a.current->value("rasterDenoise", true);
                        const bool direct = a.current->value("rasterNativeDirect", false);
                        c.rasterDenoiser = !enabled ? RasterDenoiser::Raw :
                                           direct ? RasterDenoiser::DIRECT : RasterDenoiser::Auto;
                    }
                    // Old files used a sampling period. Keep tiled (0) and upgrade all rotating schedules to full rate.
                    if (!a.current->contains("rasterLocalLightSamples") && a.current->contains("rasterLocalLightPeriod"))
                    {
                        uint32_t period{};
                        a.named("rasterLocalLightPeriod", period);
                        if (period == 3 || period > 4) throw std::runtime_error("invalid local light period");
                        c.rasterLocalLightSamples = period ? 1u : 0u;
                    }
                }
                VALUES(c.rasterLightSampler, c.rasterNEEAT, c.rasterLightSTBN);
                VALUES(c.rasterDenoiser, c.rasterDirectSpatial, c.rasterDirectConfidence);
                VALUES(c.transparency, c.oitTileSize, c.oitSlices, c.oitRange, c.oitAdaptive, c.oitGridShading);
                // Capture and Replay match are transient diagnostics.
                bool frontDirect = c.frontLayer == RasterFrontLayer::Full;
                a.named("frontDirect", frontDirect);
                VALUES(c.backLayer, c.transmissionShadows);
                auto casters = c.rasterShadowCasters;
                if (casters > RasterShadowCasters::OpaqueOnly) casters = RasterShadowCasters::Full;
                a.named("rasterShadowCasters", casters);
                if constexpr (A::loading)
                    c.rasterShadowCasters = casters <= RasterShadowCasters::OpaqueOnly ? casters : RasterShadowCasters::Full;
                if constexpr (A::loading)
                    c.frontLayer = frontDirect ? RasterFrontLayer::Full : RasterFrontLayer::Off;
                a.named("viewFlags,cullFlags", c.viewFlags.value, c.cullFlags.value);
                VALUES(c.probeSpecularOcclusion, c.probeExactVisibility, c.probeSharedVisibility, u.probeNoiseRadius,
                       u.lodThreshold, u.rasterRTShadowBias,
                       c.rasterMinLightTileIncidentEnergy, c.rasterShadowScalePercent, c.rasterLocalLightSamples,
                       c.rasterGIScalePercent, c.rasterBilinearUpsampling, c.rasterDenoiseTemporal,
                       c.rasterReflectionStrength, c.rasterReflectionMaxRoughness, c.rasterReflectionMaxDistance,
                       c.rasterReflectionOriginBias, c.rasterReflectionDepthTolerance, c.rasterReflectionScreenFade,
                       c.rasterIndirectStrength, c.rasterIndirectSamples, c.rasterIndirectMaxDistance,
                       c.rasterIndirectOriginBias, c.rasterIndirectDepthTolerance, c.rasterIndirectScreenFade);
                if constexpr (A::loading)
                    u.probeNoiseRadius = std::clamp(u.probeNoiseRadius, 0.f, .05f);
                group("gtao", [&]
                {
                    VALUES(v.enableGTAO, v.gtao.radiusPixels, v.gtao.radiusWorld, v.gtao.intensity, v.gtao.bias,
                           v.gtao.directionCount, v.gtao.stepCount);
                });
                group("taa", [&]
                {
                    VALUES(v.enableTAA, v.taa.historyWeight, v.taa.jitterSpread, v.taa.sampleCount, v.taa.neighborhoodClamp);
                });
            });
            group("neeAT", [&]
            {
                VALUES(u.neeATHistoryShare, u.neeATMinSamples, u.neeATWeightExponent);
                VALUES(u.neeATJitter, u.neeATTopUp, u.neeATIndependentRNG, u.neeATDenseFeedback, u.neeATCandidates);
            });
            group("pathTracing", [&]
            {
                VALUES(c.ptSampler, c.lightSamplerMode, c.ptNEEAT, c.energyCompensation, c.ptPrimaryLightVisibility,
                       c.ptShaderExecutionReordering, u.ptMaxBounces, u.ptFireflyClamp);
            });
            group("ppt", [&] { VALUES(u.ptSamplesPerPixel, v.sampleLimit, v.renderSamples, v.renderSeconds); });
            group("rtpt", [&]
            {
                VALUES(c.ptSharc, c.ptDenoise, c.ptDenoiseTemporal, c.ptLightingSampling,
                       c.ptDenoiseDiffuseHistory, c.ptDenoiseSpecularHistory);
            });
            group("textures", [&]
            {
                VALUES(c.textureAnisoEnable, c.textureAnisoLevel, c.textureTrilinear, c.forceTextureLOD0,
                       streaming.budgetMiB, streaming.uploadMiB, streaming.fixedMip, streaming.detailBias,
                       streaming.fixed, streaming.feedback, streaming.streamPT);
            });
            group("postprocess", [&]
            {
                VALUES(v.bypassPost, v.sdrViewLUT, v.hdrViewLUT, v.exposureOffset, v.adaptationHalfLife,
                       v.meter.autoExposure, v.meter.autoFocus, v.meter.focusPoint, v.focusBias, v.meter.histogram);
                group("orbitLens", [&]
                {
                    auto lens = v.documentOrbitLens.value_or(v.lens);
                    VALUES(lens.dof, lens.sensor, lens.fstop, lens.focus, lens.blades, lens.bladeRotation, lens.apertureRatio);
                    if constexpr (A::loading)
                        v.lens = lens;
                });
                group("motionBlur", [&] { VALUES(v.enableMotionBlur, v.motionBlur.shutterMs, v.motionBlur.maxSamples); });
                group("bloom", [&] { VALUES(v.enableBloom, v.bloom.threshold, v.bloom.intensity); });
                group("vignette", [&] { VALUES(v.enableVignette, v.vignetteIntensity, v.vignetteSmoothness); });
                group("grading", [&]
                {
                    VALUES(v.enableColorGrading, v.grading.temperature, v.grading.tint, v.grading.saturation,
                           v.grading.contrast, v.grading.channelMixer);
                });
            });
#undef VALUES
        }

        void ValidateRenderSettings(CameraSettings& v, GPUScene::TextureStreamingSettings& streaming)
        {
            auto& c = v.config;
            auto& u = v.ubo;
            if (c.ptSampler > PTSampler::Sobol || c.lightSamplerMode > LightSampler::Uniform ||
                c.rasterLightSampler > LightSampler::Uniform || c.ptLightingSampling > PTLightingSampling::Quarter ||
                c.rasterLocalLightSamples == 3 || c.rasterLocalLightSamples > 4 || c.rasterDirectConfidence > 2 ||
                c.rasterDenoiser > RasterDenoiser::DIRECT)
                throw std::runtime_error("invalid render sampling mode");
            c.viewFlags &= kRasterRTFeatures | kRasterShadowModifiers;
            c.cullFlags &= CullFlagsBits::Frustum | CullFlagsBits::Occlusion | CullFlagsBits::Backface;
            c.materialFlags &= MaterialFlagsBits::DbgWhiteBaseColor | MaterialFlagsBits::DbgDiffuseOnly;
            if (size_t(v.resolutionPreset) >= std::size(viewportResolutions)) v.resolutionPreset = 0;
            if (unsigned(v.sdrViewLUT) >= kViewLUTSdrCount) v.sdrViewLUT = kDefaultViewLUTSdr;
            if (unsigned(v.hdrViewLUT) >= kViewLUTHdrCount) v.hdrViewLUT = kDefaultViewLUTHdr;

            // Hand-edited files bypass the inspector's limits, including the TAA sample divisor.
            auto limit = []<class T>(T& value, T low, T high) { value = std::clamp(value, low, high); };
            limit(v.resolutionPercent, 25, 100);
            limit(c.fogRenderScalePercent, 1u, 100u);
            limit(c.froxel.tileSize, 4u, 128u);
            c.froxel.slices = std::max(c.froxel.slices, 1u);
            limit(c.froxel.budgetMiB, 16u, 2048u);
            limit(c.froxel.depthDistributionScale, 1.f, 1024.f);
            limit(c.froxel.lighting, 0u, 3u);
            limit(c.froxel.range, .01f, 1e5f);
            limit(c.froxel.startDistance, 0.f, FroxelSettings::MaxStart(c.froxel.range));
            limit(c.froxel.historyWeight, 0.f, .98f);
            limit(c.froxel.historyMissSamples, 1u, 4u);
            if (c.backLayer > RasterBackLayer::Unlit) c.backLayer = RasterBackLayer::FullForward;
            if (c.transparency < RasterTransparency::ForwardReference || c.transparency > RasterTransparency::AVBOIT)
                c.transparency = RasterTransparency::ForwardReference;
            limit(c.oitTileSize, 4u, 128u);
            limit(c.oitSlices, 1u, 256u);
            limit(c.oitRange, .01f, 1e5f);
            limit(u.fogViewSteps, 1u, 256u);
            limit(u.fogShadowSteps, 1u, 64u);
            limit(u.ptFogShadowSamples, 1u, 16u);
            limit(v.blasLODError, 0.f, 100.f);
            limit(u.lodThreshold, 1e-8f, 1.f);
            limit(u.rasterRTShadowBias, 0.f, .1f);
            limit(c.rasterMinLightTileIncidentEnergy, 0.f, 10.f);
            limit(c.rasterShadowScalePercent, 1u, 100u);
            limit(c.rasterGIScalePercent, 1u, 100u);
            limit(c.rasterReflectionStrength, 0.f, 1.f);
            limit(c.rasterReflectionMaxRoughness, .01f, 1.f);
            limit(c.rasterReflectionMaxDistance, .01f, 10000.f);
            limit(c.rasterReflectionOriginBias, 0.f, .05f);
            limit(c.rasterReflectionDepthTolerance, 0.f, .1f);
            limit(c.rasterReflectionScreenFade, 0.f, .25f);
            limit(c.rasterIndirectStrength, 0.f, 1.f);
            limit(c.rasterIndirectSamples, 1u, 8u);
            limit(c.rasterIndirectMaxDistance, .01f, 10000.f);
            limit(c.rasterIndirectOriginBias, 0.f, .05f);
            limit(c.rasterIndirectDepthTolerance, 0.f, .1f);
            limit(c.rasterIndirectScreenFade, 0.f, .25f);
            limit(v.gtao.radiusPixels, 4.f, 96.f);
            limit(v.gtao.radiusWorld, .1f, 8.f);
            limit(v.gtao.intensity, 0.f, 6.f);
            limit(v.gtao.bias, 0.f, .25f);
            limit(v.gtao.directionCount, 1u, 8u);
            limit(v.gtao.stepCount, 1u, 16u);
            limit(v.taa.historyWeight, 0.f, .99f);
            limit(v.taa.jitterSpread, 0.f, 2.f);
            limit(v.taa.sampleCount, 2u, 32u);
            limit(u.neeATHistoryShare, 0.f, .95f);
            limit(u.neeATMinSamples, 1u, 8u);
            limit(u.neeATWeightExponent, 0.f, 2.f);
            limit(u.neeATJitter, 0u, 1u);
            limit(u.neeATTopUp, 0u, 1u);
            limit(u.neeATIndependentRNG, 0u, 1u);
            limit(u.neeATDenseFeedback, 0u, 1u);
            limit(u.neeATCandidates, 1u, 8u);
            limit(u.ptMaxBounces, 0u, 100u);
            limit(u.ptFireflyClamp, 1.f, 100.f);
            limit(u.ptSamplesPerPixel, 1u, 64u);
            limit(v.sampleLimit, 0, 4096);
            v.renderSamples = std::max(v.renderSamples, 0);
            v.renderSeconds = std::max(v.renderSeconds, 0);
            limit(c.ptDenoiseDiffuseHistory, 1u, 64u);
            limit(c.ptDenoiseSpecularHistory, 1u, 64u);
            limit(c.textureAnisoLevel, 1.f, 16.f);
            limit(streaming.budgetMiB, 1u, 8192u);
            limit(streaming.uploadMiB, 1u, 64u);
            limit(streaming.fixedMip, 0u, 15u);
            limit(streaming.detailBias, -4, 4);
            limit(v.exposureOffset, -12.f, 12.f);
            limit(v.adaptationHalfLife, 0.f, 5.f);
            v.meter.focusPoint = glm::clamp(v.meter.focusPoint, 0.f, 1.f);
            limit(v.lens.sensor, 1.f, 100.f);
            limit(v.lens.fstop, .1f, 128.f);
            limit(v.lens.focus, .1f, 1000.f);
            limit(v.lens.blades, 0u, 16u);
            limit(v.lens.apertureRatio, .01f, 16.f);
            limit(v.motionBlur.shutterMs, 0.f, 100.f);
            limit(v.motionBlur.maxSamples, 4u, 32u);
            limit(v.bloom.threshold, 0.f, 16.f);
            limit(v.bloom.intensity, 0.f, 2.f);
            limit(v.vignetteIntensity, 0.f, 1.f);
            limit(v.vignetteSmoothness, .01f, 1.f);
            limit(v.grading.temperature, Postprocess::kMinTemperature, Postprocess::kMaxTemperature);
            limit(v.grading.tint, -100.f, 100.f);
            limit(v.grading.saturation, 0.f, 2.f);
            limit(v.grading.contrast, .25f, 2.f);
            for (int i = 0; i < 3; ++i)
                v.grading.channelMixer[i] = glm::clamp(v.grading.channelMixer[i], -2.f, 2.f);
        }

        String Hex(Span<const uint8_t> bytes)
        {
            constexpr char digits[] = "0123456789abcdef";
            String s(bytes.size() * 2, '0');
            for (size_t i = 0; i < bytes.size(); ++i)
            {
                s[2 * i] = digits[bytes[i] >> 4];
                s[2 * i + 1] = digits[bytes[i] & 15];
            }
            return s;
        }
        void Unhex(Json const& j, Writer& w)
        {
            auto const& s = j.get_ref<JsonString const&>();
            if (s.size() % 2)
                throw std::runtime_error("incomplete resource payload");
            auto digit = [](char c)
            {
                if (c >= '0' && c <= '9')
                    return c - '0';
                if (c >= 'a' && c <= 'f')
                    return c - 'a' + 10;
                throw std::runtime_error("invalid resource payload");
            };
            for (size_t i = 0; i < s.size(); i += 2)
                w.field(uint8_t(digit(s[i]) * 16 + digit(s[i + 1])));
        }
        // Scratch storage for transferring a single JSON record through the history codec.
        SceneData Scratch(Section section)
        {
            SceneData s;
            switch (section)
            {
            case Section::Nodes:
                s.nodes.resize(1);
                break;
            case Section::Skins:
                s.skins.resize(1);
                break;
            case Section::Materials:
                s.materials.resize(1);
                s.materialNames.resize(1);
                break;
            case Section::Textures:
                s.textures.resize(1);
                break;
            case Section::Meshes:
                s.meshes.resize(1);
                break;
            case Section::Instances:
                s.instances.resize(1);
                break;
            case Section::Volumes:
                s.volumes.resize(1);
                break;
            case Section::Cameras:
                s.cameras.resize(1);
                break;
            case Section::Lights:
                s.lights.resize(1);
                break;
            case Section::Clips:
                s.clips.resize(1);
                break;
            case Section::Tracks:
                s.tracks.resize(1);
                break;
            case Section::Components:
                s.components.resize(1);
                break;
            default:
                break;
            }
            return s;
        }
    } // namespace

    void RenderSettings::Capture(CameraSettings const& view, GPUScene::TextureStreamingSettings const& streaming)
    {
        values.clear();
        Writer writer{values};
        RenderFields(writer, view, streaming);
    }

    void RenderSettings::Apply(CameraSettings& view, GPUScene::TextureStreamingSettings& streaming,
                               bool rayQueries, Optional<RendererKind> overridePipeline) const
    {
        Reader reader{values};
        RenderFields(reader, view, streaming);
        CHECK(reader.Done());
        view.documentOrbitLens.reset();
        auto requested = overridePipeline.value_or(view.pipeline);
        auto active = rayQueries ? requested : Pipeline::Raster;
        view.documentPipeline.reset();
        if (active != view.pipeline)
        {
            view.documentPipeline = view.pipeline;
            view.pipeline = active;
        }
        view.pendingScale = view.resolutionPercent;
        view.pendingShadowScale = int(view.config.rasterShadowScalePercent);
        view.pendingGIScale = int(view.config.rasterGIScalePercent);
        view.pendingFogScale = int(view.config.fogRenderScalePercent);
        view.ubo.ptPrimaryLightVisibility = view.config.ptPrimaryLightVisibility;
    }

    SharedPtr<ProjectLibrary> OpenBatchProject(char const* path, String& error)
    {
        // Batch import needs only the source directory; a scene may reference assets being repaired.
        try
        {
            MappedInputStream file(path);
            if (!file)
                throw std::runtime_error("cannot open project");
            auto doc = Json::parse(file,
                                   [](int depth, Json::parse_event_t event, Json& value)
                                   {
                                       return event != Json::parse_event_t::key ||
                                           (depth == 1 &&
                                            (value == "format" || value == "version" || value == "assetFolder"));
                                   });
            if (doc.at("format") != "Foundation Scene" || doc.at("version") != 1)
                throw std::runtime_error("unsupported Foundation Scene JSON format");
            String folder;
            if (doc.contains("assetFolder"))
            {
                auto const& value = doc.at("assetFolder").get_ref<JsonString const&>();
                folder.assign(value.data(), value.size());
            }
            if (folder.empty() || folder.find('\0') != String::npos)
                throw std::runtime_error("project requires an assetFolder");
            return ProjectLibrary::Open(path, folder, false, error);
        }
        catch (std::exception const& e)
        {
            error = e.what();
            return {};
        }
    }

    bool SaveJSONDocument(char const* path, DocumentImage const& image, String& error, String const& folder)
    {
        try
        {
            SceneData scene;
            if (!DecodeDocument(image, scene))
                throw std::runtime_error("invalid scene snapshot");
            if (folder.empty() && !scene.BakeTimelineSlots(error)) return false;
            // Linked project clips store the binding and channel IDs. Portable documents embed their keys.
            auto empty = ConstructShared<ChannelKeys>(GLOBAL_ALLOC);
            for (auto& clip : scene.clips)
            {
                if (clip.assetID.empty()) continue;
                if (folder.empty() || !clip.targetRoot)
                {
                    if (!clip.issue.empty()) throw std::runtime_error(clip.issue.c_str());
                    // Keep the take UUID for portable Animator bindings.
                    clip.assetID.clear();
                }
                else
                    for (auto& ch : clip.channels) ch.keys = empty;
            }
            Json doc = {{"format", "Foundation Scene"}, {"version", 1}};
            if (!scene.renderSettings.Empty())
            {
                CameraSettings view;
                GPUScene::TextureStreamingSettings streaming;
                scene.renderSettings.Apply(view, streaming);
                Archive<false> writer{&doc["render"]};
                RenderFields(writer, view, streaming);
            }
            if (!scene.probeRegions.empty() || scene.probes != SceneProbes{})
            {
                auto const& s = scene.probes;
                Json item = {{"spacing", s.spacing},
                             {"samples", s.samples},
                             {"adaptiveGather", s.adaptiveGather},
                             {"gatherGuide", s.guide == ProbeGuide::Receiver ? "receiver" :
                                             s.guide == ProbeGuide::Relit ? "relit" :
                                             s.guide == ProbeGuide::Transport ? "transport" : "uniform"},
                             {"targetGatherRSE", s.targetGatherRSE},
                             {"maxGatherSamples", s.maxGatherSamples},
                             {"trainingSamples", s.trainingSamples},
                             {"adaptiveTraining", s.adaptiveTraining},
                             {"stopAtCacheRSE", s.stopAtCacheRSE},
                             {"perProbeRSE", s.perProbeRSE},
                             {"requiredConvergence", s.requiredConvergence},
                             {"initialTrainingSamples", s.initialTrainingSamples},
                             {"maxCellSamples", s.maxCellSamples},
                             {"targetCacheRSE", s.targetCacheRSE},
                             {"absoluteTrainingTolerance", s.absoluteTrainingTolerance},
                             {"bounces", s.bounces},
                             {"maxProbes", s.maxProbes},
                             {"visibility", s.visibility},
                             {"adaptiveSampling", s.adaptiveSampling},
                             {"precomputeRadianceTransfer", s.precomputeRadianceTransfer},
                             {"surfaceCache", s.surfaceCache},
                             {"lightSampler", s.lightSamplerMode == LightSampler::BVH ? "bvh" : "uniform"},
                             {"sunHalfArc", s.sunHalfArc}};
                item["regions"] = Json::array();
                for (auto const& r : scene.probeRegions)
                {
                    auto& g = r.grid;
                    Json box = {{"nodeID", scene.nodes.at(r.node).documentID},
                                {"lower", {g.lower.x, g.lower.y, g.lower.z}},
                                {"upper", {g.upper.x, g.upper.y, g.upper.z}},
                                {"minLevel", r.minLevel}, {"maxLevel", r.maxLevel}};
                    if (g.axes != mat3(1))
                        for (int i = 0; i < 3; ++i)
                            box["axes"].push_back({g.axes[i].x, g.axes[i].y, g.axes[i].z});
                    item["regions"].push_back(std::move(box));
                }
                if (s.field)
                {
                    // Content-addressed siblings preserve the previous document on an interrupted save.
                    Vector<unsigned char> payload(GLOBAL_ALLOC);
                    if (!EncodeProbeVolume(*s.field, payload))
                        throw std::runtime_error("invalid probe field");
                    auto hash = FNV1a64CombineBytes(kFNV1a64OffsetBasis, payload.data(), payload.size());
                    auto name = Format("probes-{:016x}.fapv", hash);
                    auto filename = ProjectLibrary::Text(std::filesystem::u8path(path).parent_path() / name.c_str());
                    if (!SaveProbeVolume(filename.c_str(), *s.field))
                        throw std::runtime_error("could not save probe field");
                    item["file"] = name.c_str();
                }
                doc["diffuseProbes"] = std::move(item);
            }
            if (scene.lightmap != SceneLightmap{})
            {
                auto const& lm = scene.lightmap;
                auto const& s = lm.settings;
                Json item = {{"enabled", lm.enabled},
                             {"size", lm.size},
                             {"samples", lm.samples},
                             {"bounces", lm.bounces},
                             {"surfaceCache", s.surfaceCache},
                             {"trainingSamples", s.trainingSamples},
                             {"adaptiveTraining", lm.adaptiveTraining},
                             {"targetCacheRSE", s.targetCacheRSE},
                             {"cellSize", s.cellSize},
                             {"guidedGather", s.guidedGather},
                             {"guideFeedback", s.guideFeedback},
                             {"adaptiveGather", lm.adaptiveGather},
                             {"minSamples", s.minSamples},
                             {"targetGatherRSE", s.targetGatherRSE},
                             {"absoluteError", s.absoluteError}};
                if (lm.field)
                {
                    Vector<uint8_t> payload(GLOBAL_ALLOC);
                    if (!EncodeLightmap(*lm.field, payload))
                        throw std::runtime_error("invalid lightmap");
                    auto hash = FNV1a64CombineBytes(kFNV1a64OffsetBasis, payload.data(), payload.size());
                    auto name = Format("lightmap-{:016x}.flm", hash);
                    auto filename = ProjectLibrary::Text(std::filesystem::u8path(path).parent_path() / name.c_str());
                    if (!SaveLightmap(filename.c_str(), *lm.field))
                        throw std::runtime_error("could not save lightmap");
                    item["file"] = name.c_str();
                    if (lm.sceneHash)
                        item["sceneHash"] = lm.sceneHash;
                }
                doc["lightmap"] = std::move(item);
            }
            if (!folder.empty())
                doc["assetFolder"] = folder.c_str();
            Vector<bool> active(scene.nodes.size(), false, GLOBAL_ALLOC);
            for (int i : scene.order)
                active.at(i) = true;
            HashMap<void const*, size_t> meshIDs(GLOBAL_ALLOC), imageIDs(GLOBAL_ALLOC);
            auto resource = [&](Json& row, auto const& ptr, auto& ids, char const* key, auto encode)
            {
                if (!ptr)
                    return;
                auto [it, added] = ids.emplace(ptr.get(), ids.size());
                row["resource"] = it->second;
                if (added)
                    doc[key].push_back(encode());
            };
            for (size_t k = 0; k < image.size(); ++k)
            {
                auto section = Section(k);
                doc[sections[k]] = Json::array();
                for (size_t i = 0; i < image[k].size(); ++i)
                {
                    auto const& record = *image[k][i];
                    Json row = Json::object();
                    if (k >= size_t(Section::Nodes))
                        row["id"] = record.id;
                    Archive<false> a{&row};
                    Transfer(a, section, scene, i, section == Section::Nodes && !active[i]);
                    // Persist animation references by document ID even when the arrays are reordered.
                    if (section == Section::Clips && !scene.clips[i].assetID.empty())
                        for (auto& ch : row.at("channels"))
                        {
                            ch["nodeID"] = scene.nodes.at(ch.at("node").get<size_t>()).documentID;
                            ch.erase("node");
                            ch.erase("times");
                            ch.erase("values");
                        }
                    if (section == Section::Tracks)
                        for (auto& strip : row.at("strips"))
                        {
                            strip["clipID"] = scene.clips.at(strip.at("clip").get<size_t>()).documentID;
                            strip.erase("clip");
                        }
                    resource(row, record.mesh, meshIDs, "meshResources",
                             [&]() -> Json
                             {
                                 auto& m = scene.meshes[i];
                                 if (!folder.empty() && !m.assetID.empty())
                                     return {{"asset", m.assetID.c_str()}, {"part", m.part.c_str()}};
                                 auto& mesh = *record.mesh;
                                 Vector<uint8_t> bytes(GLOBAL_ALLOC);
                                 Writer w{bytes};
                                 WriteMeshData(w, mesh);
                                 return {{"data", Hex(bytes).c_str()}};
                             });
                    resource(row, record.image, imageIDs, "imageResources",
                             [&]() -> Json
                             {
                                 auto& t = *record.image;
                                 if (!folder.empty() && section == Section::Settings && !scene.environmentAsset.empty())
                                     return {{"asset", scene.environmentAsset.c_str()}};
                                 if (!folder.empty() && section == Section::Textures &&
                                     !scene.textures[i].assetID.empty())
                                 {
                                     auto& src = scene.textures[i];
                                     Json j = {{"asset", src.assetID.c_str()},
                                               {"srgb", t.GetFormat() == RHIResourceFormat::R8G8B8A8Srgb}};
                                     if (!src.part.empty())
                                         j["part"] = src.part.c_str();
                                     return j;
                                 }
                                 Vector<uint8_t> bytes(GLOBAL_ALLOC);
                                 Writer w{bytes};
                                 w(t.magic, t.header, t.header10);
                                 w.array(t.bytes);
                                 return {{"data", Hex(bytes).c_str()}};
                             });
                    // ordered_json may relocate root members when a resource table is first inserted.
                    doc[sections[k]].push_back(std::move(row));
                }
                if (section == Section::Settings || section == Section::Order)
                {
                    auto single = std::move(doc[sections[k]][0]);
                    if (section == Section::Order)
                    {
                        auto order = std::move(single["order"]);
                        single = std::move(order);
                    }
                    doc[sections[k]] = std::move(single);
                }
            }
            auto temp = Format("{}.{}-{}.tmp", path, SDL_GetTicksNS(), SDL_rand_bits());
            auto contents = doc.dump(2) + "\n";
            if (!SDL_SaveFile(temp.c_str(), contents.data(), contents.size()))
            {
                error = SDL_GetError();
                SDL_RemovePath(temp.c_str());
                return false;
            }
            if (auto ec = Platform::ReplaceFileGeneration(temp, path))
            {
                error = Format("Cannot replace {}: {}", path, ec.message());
                SDL_RemovePath(temp.c_str());
                return false;
            }
            error.clear();
            return true;
        }
        catch (std::exception const& e)
        {
            error = Format("Cannot save {}: {}", path, e.what());
            return false;
        }
    }

    bool DecodeJSONDocument(Span<const uint8_t> input, Vector<uint8_t>& bytes, String& error,
                            ProbeDocument& probes, LightmapReference& lightmapRef,
                            RenderSettings& renderSettings)
    {
        try
        {
            Json doc = Json::parse(input.begin(), input.end());
            if (doc.at("format") != "Foundation Scene" || doc.at("version") != 1)
                throw std::runtime_error("unsupported Foundation Scene JSON format");
            String folder;
            if (doc.contains("assetFolder"))
            {
                auto const& raw = doc.at("assetFolder").get_ref<JsonString const&>();
                folder.assign(raw.data(), raw.size());
            }
            if (doc.contains("render"))
            {
                auto& render = doc.at("render");
                if (!render.is_object())
                    throw std::runtime_error("expected render settings object");
                CameraSettings view;
                view.pipeline = Pipeline::Progressive;
                if (doc.contains("settings"))
                    view.sdrViewLUT = doc.at("settings").value("sdrViewLUT", kDefaultViewLUTSdr);
                GPUScene::TextureStreamingSettings streaming;
                Archive<true> reader{&render};
                RenderFields(reader, view, streaming);
                ValidateRenderSettings(view, streaming);
                renderSettings.Capture(view, streaming);
            }
            if (doc.contains("diffuseProbes"))
            {
                auto const& item = doc.at("diffuseProbes");
                // Older documents can keep their box geometry. Independent
                // field files and per-volume bake settings are obsolete.
                auto const& boxes = item.is_array() ? item : item.at("regions");
                if (!boxes.is_array())
                    throw std::runtime_error("invalid diffuse probe regions");
                for (auto const& box : boxes)
                {
                    auto& ref = probes.regions.emplace_back();
                    auto& r = ref.region;
                    ref.owner = box.at("nodeID").get<uint64_t>();
                    if (!ref.owner)
                        throw std::runtime_error("missing probe volume owner");
                    for (int i = 0; i < 3; ++i)
                    {
                        r.grid.lower[i] = box.at("lower").at(i);
                        r.grid.upper[i] = box.at("upper").at(i);
                        if (box.contains("axes"))
                            for (int j = 0; j < 3; ++j)
                                r.grid.axes[i][j] = box.at("axes").at(i).at(j);
                    }
                    r.minLevel = box.value("minLevel", 0);
                    r.maxLevel = box.value("maxLevel", 2);
                    if (!r.grid.Size() || r.minLevel < 0 || r.maxLevel > 2 || r.maxLevel < r.minLevel)
                        throw std::runtime_error("invalid probe bounds or subdivision range");
                }
                if (item.is_object())
                {
                    auto& a = probes.settings;
                    a.spacing = item.at("spacing");
                    a.samples = item.at("samples");
                    a.adaptiveGather = item.value("adaptiveGather", false);
                    if (item.contains("gatherGuide"))
                    {
                        auto const& guide = item.at("gatherGuide");
                        if (guide == "uniform") a.guide = ProbeGuide::Uniform;
                        else if (guide == "transport") a.guide = ProbeGuide::Transport;
                        else if (guide == "relit") a.guide = ProbeGuide::Relit;
                        else if (guide == "receiver") a.guide = ProbeGuide::Receiver;
                        else throw std::runtime_error("invalid PRT gather guide");
                    }
                    a.targetGatherRSE = item.value("targetGatherRSE", a.targetGatherRSE);
                    a.maxGatherSamples = item.value("maxGatherSamples", a.maxGatherSamples);
                    a.trainingSamples = item.value("trainingSamples", 0u);
                    a.adaptiveTraining = item.value("adaptiveTraining", false);
                    a.stopAtCacheRSE = item.value("stopAtCacheRSE", false);
                    a.perProbeRSE = item.value("perProbeRSE", false);
                    a.requiredConvergence = item.value("requiredConvergence", a.requiredConvergence);
                    a.initialTrainingSamples = item.value("initialTrainingSamples", ProbePresets::Open.initialTraining);
                    a.maxCellSamples = item.value("maxCellSamples", 16384u);
                    a.targetCacheRSE = item.value("targetCacheRSE", ProbePresets::Open.targetRSE);
                    a.absoluteTrainingTolerance = item.value("absoluteTrainingTolerance", ProbePresets::Open.absoluteTolerance);
                    a.bounces = item.at("bounces");
                    a.maxProbes = item.at("maxProbes");
                    a.visibility = item.at("visibility");
                    a.adaptiveSampling = item.at("adaptiveSampling");
                    a.surfaceCache = item.value("surfaceCache", a.surfaceCache);
                    auto sampler = item.value("lightSampler", "bvh");
                    if (sampler != "bvh" && sampler != "uniform")
                        throw std::runtime_error("invalid probe light sampler");
                    a.lightSamplerMode = sampler == "bvh" ? LightSampler::BVH : LightSampler::Uniform;
                    a.precomputeRadianceTransfer =
                        item.value("precomputeRadianceTransfer", a.precomputeRadianceTransfer);
                    a.sunHalfArc = item.at("sunHalfArc");
                    if (!(std::isfinite(a.spacing) && a.spacing > 0 && a.samples && a.samples <= (1u << 20) &&
                          a.targetGatherRSE > 0 && a.targetGatherRSE <= 1 &&
                          a.maxGatherSamples && a.maxGatherSamples <= (1u << 20) &&
                          (!a.adaptiveGather || a.maxGatherSamples >= a.samples) &&
                          a.trainingSamples <= (1u << 20) && a.bounces <= 16 &&
                          a.initialTrainingSamples && a.initialTrainingSamples <= (1u << 20) &&
                          a.maxCellSamples <= (1u << 20) &&
                          a.requiredConvergence && a.requiredConvergence <= 100 &&
                          a.targetCacheRSE > 0 && a.targetCacheRSE <= 1 &&
                          std::isfinite(a.absoluteTrainingTolerance) && a.absoluteTrainingTolerance >= 0 &&
                          a.maxProbes <= (1u << 20) && a.sunHalfArc >= 0 && a.sunHalfArc < 180))
                        throw std::runtime_error("invalid probe settings");
                }
                if (item.contains("file"))
                {
                    auto const& rawName = item.at("file").get_ref<JsonString const&>();
                    StringView name(rawName.data(), rawName.size());
                    if (name.size() != 28 || !name.starts_with("probes-") || !name.ends_with(".fapv") ||
                        name.substr(7, 16).find_first_not_of("0123456789abcdef") != StringView::npos)
                        throw std::runtime_error("invalid diffuse probe reference");
                    probes.file.assign(name.data(), name.size());
                }
            }
            if (doc.contains("lightmap"))
            {
                auto const& item = doc.at("lightmap");
                if (!item.is_object())
                    throw std::runtime_error("invalid lightmap");
                lightmapRef.present = true;
                auto& lm = lightmapRef.lightmap;
                auto& s = lm.settings;
                lm.enabled = item.value("enabled", false);
                lm.size = item.value("size", lm.size);
                lm.samples = item.value("samples", lm.samples);
                lm.bounces = item.value("bounces", lm.bounces);
                s.surfaceCache = item.value("surfaceCache", s.surfaceCache);
                s.trainingSamples = item.value("trainingSamples", s.trainingSamples);
                lm.adaptiveTraining = item.value("adaptiveTraining", lm.adaptiveTraining);
                s.targetCacheRSE = item.value("targetCacheRSE", s.targetCacheRSE);
                s.cellSize = item.value("cellSize", s.cellSize);
                s.guidedGather = item.value("guidedGather", s.guidedGather);
                s.guideFeedback = item.value("guideFeedback", s.guideFeedback);
                lm.adaptiveGather = item.value("adaptiveGather", lm.adaptiveGather);
                s.minSamples = item.value("minSamples", s.minSamples);
                s.targetGatherRSE = item.value("targetGatherRSE", s.targetGatherRSE);
                s.absoluteError = item.value("absoluteError", s.absoluteError);
                lm.sceneHash = item.value("sceneHash", uint64_t(0));
                if (!lm.Valid() || (lm.adaptiveGather && s.minSamples > lm.samples))
                    throw std::runtime_error("invalid lightmap settings");
                if (item.contains("file"))
                {
                    auto const& rawName = item.at("file").get_ref<JsonString const&>();
                    StringView name(rawName.data(), rawName.size());
                    if (name.size() != 29 || !name.starts_with("lightmap-") || !name.ends_with(".flm") ||
                        name.substr(9, 16).find_first_not_of("0123456789abcdef") != StringView::npos)
                        throw std::runtime_error("invalid lightmap reference");
                    lightmapRef.file.assign(name.data(), name.size());
                }
            }
            Writer w{bytes};
            constexpr char magic[] = "Foundation document";
            w.raw(magic, sizeof(magic));
            w(folder.empty() ? templateVersion : projectVersion);
            if (!folder.empty())
                w(folder);
            auto indices = [&](const char* name)
            {
                HashMap<uint64_t, size_t> result(GLOBAL_ALLOC);
                if (doc.contains(name))
                    for (auto const& row : doc.at(name))
                        result.emplace(row.at("id").get<uint64_t>(), result.size());
                return result;
            };
            auto nodes = indices("nodes"), clips = indices("clips");
            // Feed the same typed records and resource tables to the shared validator and project resolver.
            for (size_t k = 0; k < std::size(sections); ++k)
            {
                auto section = Section(k);
                Json rows;
                if (section == Section::Settings)
                    rows = Json::array({doc.value("settings", Json::object())});
                else if (section == Section::Order)
                {
                    auto order = doc.value("order", Json::array());
                    if (!doc.contains("order") && doc.contains("nodes"))
                        for (size_t i = 0; i < doc.at("nodes").size(); ++i)
                            order.push_back(i);
                    rows = Json::array({Json{{"order", std::move(order)}}});
                }
                else
                    rows = doc.value(sections[k], Json::array());
                if (!rows.is_array())
                    throw std::runtime_error(sections[k]);
                w(uint64_t(rows.size()));
                for (auto& row : rows)
                {
                    if (!row.is_object())
                        throw std::runtime_error("invalid scene row");
                    if (section == Section::Clips && row.contains("channels"))
                        for (auto& ch : row.at("channels"))
                            if (ch.contains("nodeID"))
                                ch["node"] = nodes.at(ch.at("nodeID").get<uint64_t>());
                    if (section == Section::Tracks && row.contains("strips"))
                        for (auto& strip : row.at("strips"))
                            if (strip.contains("clipID"))
                                strip["clip"] = clips.at(strip.at("clipID").get<uint64_t>());
                    auto scratch = Scratch(section);
                    Archive<true> reader{&row};
                    Transfer(reader, section, scratch, 0);
                    Vector<uint8_t> data(GLOBAL_ALLOC);
                    Writer values{data};
                    Transfer(values, section, scratch, 0, row.value("frozen", false));
                    uint64_t id = 0;
                    uint32_t index = UINT32_MAX;
                    reader.named("id,resource", id, index);
                    w(id, section == Section::Meshes ? index : UINT32_MAX,
                      section == Section::Meshes ? UINT32_MAX : index);
                    w.array(data);
                }
            }
            for (bool mesh : {true, false})
            {
                auto key = mesh ? "meshResources" : "imageResources";
                if (!doc.contains(key))
                {
                    w(uint64_t(0));
                    continue;
                }
                auto& resources = doc.at(key);
                if (!resources.is_array())
                    throw std::runtime_error("invalid resource table");
                w(uint64_t(resources.size()));
                for (auto& r : resources)
                {
                    bool linked = r.contains("asset");
                    if (!folder.empty())
                        w(uint8_t(!linked ? 0 : !mesh && r.contains("part") ? 2 : 1));
                    if (linked)
                    {
                        if (folder.empty())
                            throw std::runtime_error("asset reference needs assetFolder");
                        auto const& asset = r.at("asset").get_ref<JsonString const&>();
                        w(String(asset.data(), asset.size()));
                        if (!mesh)
                            w(r.value("srgb", false));
                        if (mesh || r.contains("part"))
                        {
                            auto const& part = r.at("part").get_ref<JsonString const&>();
                            w(String(part.data(), part.size()));
                        }
                    }
                    else
                        Unhex(r.at("data"), w);
                }
            }
            return true;
        }
        catch (std::exception const& e)
        {
            error = Format("Invalid Foundation Scene JSON: {}", e.what());
            return false;
        }
    }
} // namespace Editor
