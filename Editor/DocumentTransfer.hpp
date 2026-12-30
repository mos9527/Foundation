#pragma once
#include "DocumentCodec.hpp"

namespace Editor::DocumentIO
{
    template <class A, class... T>
    void OptionalSource(A& a, String& id, T&... rest)
    {
        if constexpr (requires { a.source(id, rest...); })
            a.source(id, rest...);
        else
            a.group("asset source", [&] { a(id, rest...); });
    }

    template <class A, class F>
    void OptionalGroup(A& a, StringView name, bool present, F fn)
    {
        if constexpr (std::is_same_v<A, Writer>)
            a.group(name, [&]
            {
                a(present);
                if (present)
                    fn();
            });
        else if constexpr (std::is_same_v<A, Reader>)
            a.group(name, [&]
            {
                bool stored{};
                a(stored);
                if (stored)
                    fn();
            });
        else if (A::loading || present)
            a.group(name, fn);
    }

    template <class A>
    void Contribution(A& a, bool& enabled)
    {
        if constexpr (std::is_same_v<A, Writer> || std::is_same_v<A, Reader>)
            a.group("contributeGI", [&] { a(enabled); });
        else
        {
            if constexpr (A::loading)
                enabled = true;
            if (A::loading || !enabled)
                a.group("contributeGI", [&] { a(enabled); });
        }
    }

    template <class A>
    void Transfer(A& a, Section section, SceneData& s, size_t i, bool frozen = false)
    {
#define DOC_VALUES(...) a.named(#__VA_ARGS__, __VA_ARGS__)
        switch (section)
        {
        case Section::Settings:
            DOC_VALUES(s.name, s.environment, s.environmentTint, s.environmentPower, s.environmentAzimuth, s.exposure,
                       s.sdrView, s.sdrViewLUT, s.useEnvironmentMap, s.emissiveNEE);
            OptionalSource(a, s.environmentAsset);
            OptionalGroup(
                a, "modules", !s.modules.empty(),
                [&] { a.list(s.modules, [&](ScriptModule& module) { DOC_VALUES(module.path, module.source); }); });
            // Existing documents keep their authored illumination until extraction is enabled.
            if constexpr (A::loading)
            {
                s.environmentSunMode = EnvironmentSunMode::Off;
                s.probeSunSource = ProbeSunSource::Auto;
                s.probeSunNodeID = 0;
                s.mainLightSource = MainLightSource::Auto;
                s.mainLightID = 0;
            }
            // Older binary settings rows ended after modules.
            if constexpr (std::is_same_v<A, Reader>)
                if (a.Done())
                {
                    s.environmentUseShadow = true;
                    break;
                }
            DOC_VALUES(s.environmentUseShadow);
            if constexpr (std::is_same_v<A, Reader>)
                if (a.Done())
                    break;
            DOC_VALUES(s.environmentSunMode, s.environmentSunThreshold, s.environmentSunAngle);
            DOC_VALUES(s.probeSunSource, s.probeSunNodeID);
            if constexpr (std::is_same_v<A, Reader>)
                if (a.Done())
                    break;
            DOC_VALUES(s.mainLightSource, s.mainLightID);
            break;
        case Section::Order:
            a.group("order", [&] { a.array(s.order); });
            break;
        case Section::Nodes:
            {
                auto& n = s.nodes[i];
                DOC_VALUES(n.name, n.parent, n.rest.position, n.rest.rotation, n.rest.scale, n.origin,
                           n.animationTranslationOffset, n.animationRotationOffset, n.animationScaleFactor, n.joint,
                           n.visible, frozen);
                // A surviving skin can reference the last world matrix of a deleted joint.
                a.group("world",
                        [&]
                        {
                            if (frozen)
                                a(n.world);
                        });
                DOC_VALUES(n.tag);
                OptionalGroup(a, "originAsset", !n.assetID.empty(),
                              [&] { DOC_VALUES(n.assetID, n.sourceName, n.sourceKey, n.instanceRoot); });
                if constexpr (A::loading)
                    n.shapeKeys.clear();
                if constexpr (std::is_same_v<A, Reader>)
                    if (a.Done())
                        break; // Older rows and nodes without morph targets.
                if (A::loading || !n.shapeKeys.empty())
                    a.group("shapeKeys", [&]
                    {
                        a.list(n.shapeKeys, [&](ShapeKey& key)
                        {
                            DOC_VALUES(key.name, key.initial, key.weight);
                            if constexpr (A::loading)
                                key.pose = key.weight;
                        });
                    });
                break;
            }
        case Section::Components:
            {
                auto& c = s.components[i];
                DOC_VALUES(c.owner, c.type);
                a.group("fields",
                        [&]
                        {
                            a.list(c.fields,
                                   [&](ScriptField& f)
                                   {
                                       DOC_VALUES(f.name, f.type);
                                       switch (f.type)
                                       {
                                       case ScriptFieldType::Boolean:
                                           a.named("value", f.boolean);
                                           break;
                                       case ScriptFieldType::Number:
                                           a.named("value", f.number);
                                           break;
                                       case ScriptFieldType::String:
                                           a.named("value", f.text);
                                           break;
                                       default:
                                           a.named("value", f.target);
                                           break;
                                       }
                                   });
                        });
                if (c.type == "Armature")
                    OptionalGroup(a, "bones", !c.bones.empty(),
                                  [&] { a.list(c.bones, [&](BoneBinding& b) { DOC_VALUES(b.source, b.target); }); });
                if (c.type == "Animator")
                    OptionalGroup(
                        a, "mixer", !c.mixer.tree.empty() || !c.mixer.layers.empty() || !c.mixer.constraints.empty(),
                        [&]
                        {
                            a.group("tree",
                                    [&]
                                    {
                                        a.list(c.mixer.tree,
                                               [&](BlendNode& n) { DOC_VALUES(n.parameter, n.value, n.clip); });
                                    });
                            a.group("layers",
                                    [&]
                                    {
                                        a.list(c.mixer.layers,
                                               [&](AnimationLayer& layer)
                                               {
                                                   DOC_VALUES(layer.name, layer.clip, layer.weight, layer.additive,
                                                              layer.firstFrame);
                                                   a.group("mask",
                                                           [&]
                                                           {
                                                               a.list(layer.mask, [&](BoneWeight& b)
                                                                      { DOC_VALUES(b.bone, b.weight, b.children); });
                                                           });
                                               });
                                    });
                            OptionalGroup(a, "ik", !c.mixer.constraints.empty(),
                                          [&]
                                          {
                                              a.list(c.mixer.constraints, [&](IKSettings& k)
                                                     { DOC_VALUES(k.name, k.joint, k.target, k.pole, k.axis, k.weight); });
                                          });
                        });
                if (c.type == "Timeline")
                {
                    auto& p = c.timeline;
                    a.group("player",
                            [&]
                            {
                                DOC_VALUES(p.sequence, p.autoplay, p.loop, p.bindOwner, p.offset, p.speed, p.priority);
                                a.group("slots",
                                        [&]
                                        {
                                            a.list(p.slots,
                                                   [&](TimelineSlot& slot) { DOC_VALUES(slot.source, slot.target); });
                                        });
                            });
                }
                if (c.type == "ReflectionProbe")
                {
                    auto& p = c.reflection;
                    DOC_VALUES(p.halfSize, p.boxCenter, p.offset, p.bakedOrigin, p.blend, p.normalization, p.width, p.samples);
                    DOC_VALUES(p.referenceSH);
                }
                if (c.type == "AudioPlayer")
                    OptionalGroup(a, "wave", !c.audioBytes.empty(),
                                  [&]
                                  {
                                      DOC_VALUES(c.audioName);
                                      a.group("bytes", [&] { a.array(c.audioBytes); });
                                  });
                if (c.type == "LuaBehaviour")
                    DOC_VALUES(c.scriptAsset, c.scriptName, c.scriptSource);
                break;
            }
        case Section::Skins:
            a.group("joints", [&] { a.array(s.skins[i].joints); });
            a.group("inverseBind", [&] { a.array(s.skins[i].inverseBind); });
            OptionalGroup(a, "root", s.skins[i].root >= 0, [&] { a(s.skins[i].root); });
            OptionalGroup(a, "animatorRoot", s.skins[i].animatorRoot >= 0, [&] { a(s.skins[i].animatorRoot); });
            break;
        case Section::Materials:
            {
                auto& m = s.materials[i];
                a.group("name", [&] { a(s.materialNames[i]); });
                DOC_VALUES(m.baseColorTexture, m.emissiveTexture, m.metallicRoughnessTexture, m.normalTexture,
                           m.normalScale, m.transmissionTexture, m.specularTexture, m.specularColorTexture,
                           m.anisotropyTexture, m.sheenColorTexture, m.sheenRoughnessTexture, m.clearcoatTexture,
                           m.clearcoatRoughnessTexture, m.baseColorFactor, m.emissiveFactor, m.metallicFactor,
                           m.roughnessFactor, m.transmissionFactor, m.ior, m.specularFactor, m.specularColorFactor,
                           m.anisotropyStrength, m.anisotropyRotation, m.sheenColorFactor, m.sheenRoughnessFactor,
                           m.clearcoatFactor, m.clearcoatRoughnessFactor, m.subsurfaceFactor, m.subsurfaceScale,
                           m.subsurfaceColor, m.subsurfaceRadius, m.shaderBlockID, m.hairBetaM, m.hairBetaN,
                           m.hairAlpha);
                auto uv = [&](StringView name, GSUVTransform& t)
                {
                    if constexpr (A::loading)
                        t = {};
                    OptionalGroup(a, name, t != GSUVTransform{}, [&] { a(t); });
                };
                uv("baseColorUV", m.baseColorUV);
                uv("emissiveUV", m.emissiveUV);
                uv("metallicRoughnessUV", m.metallicRoughnessUV);
                uv("normalUV", m.normalUV);
                uv("transmissionUV", m.transmissionUV);
                uv("specularUV", m.specularUV);
                uv("specularColorUV", m.specularColorUV);
                uv("anisotropyUV", m.anisotropyUV);
                uv("sheenColorUV", m.sheenColorUV);
                uv("sheenRoughnessUV", m.sheenRoughnessUV);
                uv("clearcoatUV", m.clearcoatUV);
                uv("clearcoatRoughnessUV", m.clearcoatRoughnessUV);
                if constexpr (A::loading)
                {
                    m.cullMode = GSCullMode::Back;
                    m.alphaMode = GSAlphaMode::Stochastic;
                    m.alphaCutoff = 0.5f;
                    m.unlit = 0;
                }
                OptionalGroup(a, "cullMode", m.cullMode != GSCullMode::Back, [&] { a(m.cullMode); });
                if constexpr (std::is_same_v<A, Writer> || std::is_same_v<A, Reader>)
                    DOC_VALUES(m.alphaMode);
                else if (A::loading || m.alphaMode != GSAlphaMode::Stochastic)
                    a.group("alphaMode", [&] { a(m.alphaMode); });
                // Earlier binary material rows ended after alphaMode.
                if constexpr (std::is_same_v<A, Reader>)
                    if (a.Done())
                        break;
                OptionalGroup(a, "alphaCutoff", m.alphaCutoff != 0.5f, [&] { a(m.alphaCutoff); });
                OptionalGroup(a, "unlit", m.unlit != 0, [&] { a(m.unlit); });
                break;
            }
        case Section::Textures:
            {
                auto& texture = s.textures[i];
                DOC_VALUES(texture.name, texture.opaqueAlpha);
                OptionalSource(a, texture.assetID, texture.sourceRevision);
                if constexpr (requires { a.source(texture.part); })
                {
                    if (!texture.assetID.empty())
                        a.source(texture.part);
                }
                else
                    a.group("part", [&]
                    {
                        if (!texture.assetID.empty())
                            a(texture.part);
                    });
                break;
            }
        case Section::Meshes:
            {
                auto& mesh = s.meshes[i];
                DOC_VALUES(mesh.node, mesh.skin);
                OptionalSource(a, mesh.assetID, mesh.part, mesh.geometryRevision);
                break;
            }
        case Section::Instances:
            {
                auto& v = s.instances[i];
                DOC_VALUES(v.node, v.mesh, v.material, v.motionID);
                Contribution(a, v.contributeGI);
                break;
            }
        case Section::Volumes:
            {
                auto& v = s.volumes[i];
                DOC_VALUES(v.node, v.source, v.grid, v.maxResolution, v.bakedGrid);
                a.group("grids", [&] { a.list(v.grids, [&](auto& grid) { a(grid); }); });
                auto& m = v.medium;
                DOC_VALUES(m.boundsMin, m.boundsMax, m.maxDensity, m.densityScale, m.albedo, m.anisotropy,
                           m.emissionColor, m.selfShadowing);
                break;
            }
        case Section::Cameras:
            {
                auto& c = s.cameras[i];
                auto& l = c.lens;
                DOC_VALUES(c.node, c.fov, c.nearClip, c.projection, c.orthoHalfSize, c.farClip, l.dof, l.sensor,
                           l.fstop, l.focus, l.blades, l.bladeRotation, l.apertureRatio);
                break;
            }
        case Section::Lights:
            {
                auto& item = s.lights[i];
                auto& l = item.light;
                DOC_VALUES(item.node, l.flags, l.color, l.power, l.position, l.direction, l.params, l.dpdu, l.dpdv,
                           item.normalizePower, item.intensityScale);
                Contribution(a, item.contributeGI);
                break;
            }
        case Section::Clips:
            {
                auto& c = s.clips[i];
                DOC_VALUES(c.name, c.start, c.end);
                a.group("channels",
                        [&]
                        {
                            a.list(c.channels,
                                   [&](Channel& ch)
                                   {
                                       DOC_VALUES(ch.documentID, ch.node, ch.path, ch.interpolation);
                                       auto transferKeys = [&](auto& keys)
                                       {
                                           a.group("times", [&] { a.array(keys.times); });
                                           a.group("values", [&] { a.array(keys.values); });
                                       };
                                       if constexpr (A::loading)
                                       {
                                           auto keys = ConstructShared<ChannelKeys>(GLOBAL_ALLOC);
                                           transferKeys(*keys);
                                           ch.keys = std::move(keys);
                                       }
                                       else
                                           transferKeys(*ch.keys);
                                   });
                        });
                OptionalGroup(a, "binding", !c.assetID.empty() || c.targetRoot,
                              [&] { DOC_VALUES(c.assetID, c.part, c.targetRoot, c.issue, c.filtered); });
                break;
            }
        case Section::Tracks:
            {
                auto& t = s.tracks[i];
                DOC_VALUES(t.name, t.mute);
                a.group("strips",
                        [&]
                        {
                            a.list(t.strips,
                                   [&](Strip& v)
                                   {
                                       DOC_VALUES(v.documentID, v.clip, v.start, v.end, v.clipStart, v.clipEnd, v.rate,
                                                  v.influence, v.cyclic);
                                   });
                        });
                auto& data = t.data;
                OptionalGroup(a, "sequence", t.sequence != 0, [&] { a(t.sequence); });
                OptionalGroup(
                    a, "content", !data.type.empty(),
                    [&]
                    {
                        DOC_VALUES(data.type, data.start, data.end);
                        a.group("parameters",
                                [&]
                                {
                                    a.list(data.parameters,
                                           [&](TrackData::Parameter& p) { DOC_VALUES(p.name, p.value); });
                                });
                        a.group(
                            "bindings", [&]
                            { a.list(data.bindings, [&](TrackData::Binding& b) { DOC_VALUES(b.player, b.target); }); });
                        a.group("markers", [&]
                                { a.list(data.markers, [&](TrackData::Marker& m) { DOC_VALUES(m.name, m.time); }); });
                    });
                break;
            }
        default:
            break;
        }
    }

#undef DOC_VALUES
} // namespace Editor::DocumentIO
