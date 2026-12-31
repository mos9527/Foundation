#include "SceneJob.hpp"
#include <SDL3/SDL.h>
#include <fstream>
#include <nlohmann/json.hpp>
#include "Behaviour.hpp"
#include "HierarchySelection.hpp"
#include "PlayInput.hpp"

namespace Editor
{
    namespace
    {
        using Json = nlohmann::json;

        void Require(bool ok, const char* error)
        {
            if (!ok)
                throw std::runtime_error(error);
        }

        void Keys(Json const& object, std::initializer_list<StringView> allowed)
        {
            Require(object.is_object(), "Expected a JSON object.");
            for (auto const& [key, value] : object.items())
                if (std::ranges::find(allowed, StringView(key)) == allowed.end())
                    throw std::runtime_error("Unknown job option '" + key + "'.");
        }

        auto const& List(Json const& object, const char* name)
        {
            static const Json::array_t empty;
            if (!object.contains(name))
                return empty;
            return object.at(name).get_ref<Json::array_t const&>();
        }

        String Text(Json const& value)
        {
            auto const& s = value.get_ref<std::string const&>();
            Require(s.find('\0') == s.npos, "Unexpected NUL in job string.");
            return s.c_str();
        }

        uint32_t Count(Json const& value, uint32_t min, uint32_t max)
        {
            Require(value.is_number_unsigned() && value >= min && value <= max, "Integer outside allowed range.");
            return value.get<uint32_t>();
        }

        float Number(Json const& value)
        {
            Require(value.is_number() && std::isfinite(value.get<float>()), "Expected a finite number.");
            return value.get<float>();
        }

        float3 Triple(Json const& value)
        {
            Require(value.is_array() && value.size() == 3, "Expected an XYZ triple.");
            return {Number(value[0]), Number(value[1]), Number(value[2])};
        }

        Json XYZ(auto const& v) { return {v.x, v.y, v.z}; }

        int FindNode(SceneData const& scene, Json const& key)
        {
            Require(key.is_string() || key.is_number_unsigned(), "Use a node name or document ID.");
            int found = -1;
            for (int i : scene.order)
            {
                auto const& n = scene.nodes[i];
                if (key.is_string() ? key != n.name.c_str() : key != n.documentID)
                    continue;
                if (found >= 0)
                    throw std::runtime_error("Ambiguous node " + key.dump() + ". Use its document ID.");
                found = i;
            }
            if (found < 0)
                throw std::runtime_error("No live node " + key.dump() + ".");
            return found;
        }

        ProjectAsset AssetAt(ProjectLibrary& library, Json const& path, AssetType type)
        {
            auto entries = library.Entries();
            auto item = std::ranges::find(*entries, Text(path), &ProjectAsset::path);
            if (item == entries->end() || item->type != type)
                throw std::runtime_error("Missing or wrong asset type for " + path.dump() + ".");
            return *item;
        }

        // Mesh::Bounds reads deformed positions from the packed vertices. In a
        // windowed session AssetLoad prepares them before fitting or placement.
        void PrepareBounds(SceneData& scene)
        {
            bool solo = scene.AuditionOnOpen();
            scene.Evaluate(solo ? scene.clips.front().start : 0.f, solo ? 0 : -1);
            for (auto& mesh : scene.meshes)
                if (mesh.Deformable())
                    mesh.PackDeformed(scene.skins, scene.nodes);
        }

        void Place(SceneData& scene, ProjectLibrary& library, DocumentHistory& history, Json const& item)
        {
            Keys(item, {"asset", "part", "at", "name", "contributeGI", "useWorld"});
            auto model = AssetAt(library, item.at("asset"), AssetType::Model);
            String part = Text(item.value("part", ""));
            SceneData incoming;
            String error;
            if (!library.Model(model, incoming, nullptr, std::atomic_bool{}, error, false, &part))
                throw std::runtime_error(error.c_str());
            Require(!incoming.order.empty(), "Model selection has no nodes.");
            for (auto& t : incoming.textures)
                if (!library.RefreshTexture(t, !t.image || t.image->GetFormat() == RHIResourceFormat::R8G8B8A8Srgb,
                                            error))
                    throw std::runtime_error(error.c_str());
            if (item.contains("at"))
            {
                PrepareBounds(incoming);
                int root = incoming.PlaceAt(Triple(item.at("at")));
                Require(root >= 0, "Cannot place model.");
                if (item.contains("name"))
                    incoming.nodes[root].name = Text(item.at("name"));
            }
            else
                Require(!item.contains("name"), "Use 'at' to name a placement root.");
            if (item.contains("contributeGI"))
            {
                bool include = item.at("contributeGI").get<bool>();
                for (auto& mesh : incoming.instances)
                    mesh.contributeGI = include;
                for (auto& light : incoming.lights)
                    light.contributeGI = include;
            }
            if (item.value("useWorld", false))
            {
                Require(part.empty(), "useWorld requires the default model scene.");
                scene.TakeWorld(incoming);
            }
            history.RemapForAppend(incoming);
            Require(scene.Append(std::move(incoming)), "Cannot append model.");
        }

        void Attach(SceneData& scene, ProjectLibrary& library, DocumentHistory& history, Json const& item)
        {
            Keys(item, {"node", "script", "fields"});
            auto owner = scene.nodes[FindNode(scene, item.at("node"))].documentID;
            auto script = AssetAt(library, item.at("script"), AssetType::Script);
            ScriptComponent next;
            String error;
            if (!MakeBehaviour(library, script.id, next, error))
                throw std::runtime_error(error.c_str());
            next.owner = owner;
            ScriptComponent* existing = nullptr;
            for (auto& c : scene.components)
                if (c.owner == owner && c.type == next.type && c.scriptAsset == script.id)
                {
                    Require(!existing, "Multiple matching Lua attachments on this node.");
                    existing = &c;
                }
            // Refresh declarations without losing compatible overrides on repeated runs.
            next.documentID = existing ? existing->documentID : history.AllocateID();
            if (existing)
                for (auto& field : next.fields)
                {
                    auto old = std::ranges::find(existing->fields, field.name, &ScriptField::name);
                    if (old != existing->fields.end() && old->type == field.type)
                        field = *old;
                }
            if (item.contains("fields"))
                for (auto const& [key, value] : item.at("fields").get_ref<Json::object_t const&>())
                {
                    auto field = std::ranges::find(next.fields, Text(key), &ScriptField::name);
                    if (field == next.fields.end())
                        throw std::runtime_error("No declared Lua field '" + key + "'.");
                    switch (field->type)
                    {
                    case ScriptFieldType::Boolean:
                        field->boolean = value.get<bool>();
                        break;
                    case ScriptFieldType::Number:
                        Require(value.is_number(), "Expected a numeric field.");
                        field->number = value.get<double>();
                        break;
                    case ScriptFieldType::String:
                        field->text = Text(value);
                        break;
                    case ScriptFieldType::Node:
                        field->target = value == 0 ? 0 : scene.nodes[FindNode(scene, value)].documentID;
                        break;
                    case ScriptFieldType::Clip:
                        Require(value.is_number_unsigned() &&
                                    (value == 0 ||
                                     std::ranges::find(scene.clips, value.get<uint64_t>(), &Clip::documentID) !=
                                         scene.clips.end()),
                                "Expected a clip document ID.");
                        field->target = value.get<uint64_t>();
                        break;
                    default:
                        throw std::runtime_error("Unsupported Lua field type.");
                    }
                }
            if (existing)
                *existing = std::move(next);
            else
                scene.components.push_back(std::move(next));
        }

        Json NodeState(Node const& node)
        {
            Json state = {{"id", node.documentID}, {"name", node.name.c_str()}, {"position", XYZ(node.world[3])}};
            for (auto const& key : node.shapeKeys)
                state["shapeKeys"][key.name.c_str()] = key.Value();
            return state;
        }

        void Play(DocumentImage const& image, ProjectLibrary& library, Json const& job, SceneData& world, Json& result)
        {
            SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "dummy", SDL_HINT_OVERRIDE);
            PlaySession session(world);
            String error;
            auto base = SDL_GetBasePath();
            Require(base, "Cannot locate Editor packages.");
            auto packages = std::filesystem::u8path(base) / "Data" / "Editor" / "Packages";
            if (!session.Start(image, {}, error, packages, &library))
                throw std::runtime_error(error.c_str());
            auto actions = session.Actions();
            result["actions"] = Json::array();
            for (auto const& action : actions)
            {
                PlayInput binding;
                if (!binding.Resolve(action, error))
                    throw std::runtime_error(error.c_str());
                result["actions"].push_back(action.name.c_str());
            }
            for (auto const& step : List(job, "play"))
            {
                Keys(step, {"ticks", "input", "pointer", "watch"});
                auto ticks = Count(step.at("ticks"), 0, 1000000);
                auto input = step.value("input", Json::object());
                Require(input.is_object(), "Expected an input object.");
                for (auto const& [key, value] : input.items())
                    if (std::ranges::find(actions, Text(key), &PlaySession::Action::name) == actions.end())
                        throw std::runtime_error("Unknown Play action '" + key + "'.");
                for (size_t i = 0; i < actions.size(); ++i)
                {
                    auto name = actions[i].name.c_str();
                    float value = input.contains(name) ? Number(input.at(name)) : 0;
                    Require(std::abs(value) <= 1, "Input must be between -1 and 1.");
                    session.SetAxis(i, value);
                }
                if (step.contains("pointer"))
                {
                    auto d = Triple(step.at("pointer"));
                    session.AddPointerDelta(d.x, d.y, d.z);
                }
                for (uint32_t i = 0; i < ticks; ++i)
                    if (!session.Advance(PlaySession::tickSeconds, false, error))
                        throw std::runtime_error(error.c_str());
                Json nodes = Json::array();
                for (auto const& key : List(step, "watch"))
                    nodes.push_back(NodeState(world.nodes[FindNode(world, key)]));
                result["play"].push_back(
                    {{"tick", session.ticks}, {"status", session.status.c_str()}, {"nodes", nodes}});
            }
        }

        void Fit(SceneData& scene, Json const& options)
        {
            Keys(options, {"node", "spacing", "levels", "minLevel", "maxLevel", "samples", "lower", "upper"});
            auto& regions = scene.probeRegions;
            int node = options.contains("node") ? FindNode(scene, options.at("node")) : -1;
            Require(node >= 0 || regions.size() <= 1, "Select a probe owner with 'node'.");
            int index = node >= 0 ? scene.ProbeIndex(node) : regions.empty() ? -1 : 0;
            if (index < 0)
            {
                index = int(regions.size());
                regions.emplace_back().node = node;
            }
            auto& region = regions[index];
            auto& s = scene.probes;
            if (options.contains("spacing"))
            {
                s.spacing = Number(options.at("spacing"));
                Require(s.spacing > 0, "Probe spacing must be positive.");
            }
            if (options.contains("levels"))
                region.maxLevel = Count(options.at("levels"), 0, 2);
            if (options.contains("minLevel"))
                region.minLevel = Count(options.at("minLevel"), 0, 2);
            if (options.contains("maxLevel"))
                region.maxLevel = Count(options.at("maxLevel"), 0, 2);
            Require(region.minLevel <= region.maxLevel, "Minimum probe subdivision exceeds the maximum.");
            if (options.contains("samples"))
            {
                s.samples = Count(options.at("samples"), 1, 1u << 20);
                Require(!s.adaptiveGather || s.samples <= s.maxGatherSamples,
                        "Probe samples exceed the adaptive gather limit.");
            }
            auto grid = scene.ProbeWorldGrid(region);
            if (options.contains("lower") || options.contains("upper"))
            {
                grid.lower = Triple(options.at("lower"));
                grid.upper = Triple(options.at("upper"));
            }
            else
            {
                Require(VisibleMeshBounds(scene, mat4(1)).IsValid(), "Cannot fit probes without visible meshes.");
                grid = FitProbeBounds(scene, grid);
            }
            Require(scene.SetProbeWorldGrid(region, grid), "Invalid probe axes or singular parent.");
            if (region.node < 0)
                scene.CreateProbeOwner(region);
            Require(scene.ProbeWorldGrid(region).ValidBounds(), "Invalid or oversized probe bounds.");
            if (!scene.ProbeGridMatches())
                s.field.reset();
        }

        void Report(SceneData const& scene, ProjectLibrary& library, Json& result)
        {
            result["assets"] = Json::array();
            auto entries = library.Entries();
            for (auto const& asset : *entries)
                result["assets"].push_back({{"path", asset.path.c_str()}, {"id", asset.id.c_str()}});
            result["nodes"] = Json::array();
            for (int i : scene.order)
                result["nodes"].push_back(NodeState(scene.nodes[i]));
            result["instances"] = scene.instances.size();
            result["components"] = Json::array();
            for (auto const& c : scene.components)
            {
                Json row = {{"id", c.documentID}, {"owner", c.owner}, {"type", c.type.c_str()}};
                if (c.type == "LuaBehaviour")
                    row["script"] = c.scriptName.c_str();
                if (c.type == "ReflectionProbe")
                    row["baked"] = bool(c.reflection.capture);
                result["components"].push_back(std::move(row));
            }
            auto box = VisibleMeshBounds(scene, mat4(1));
            if (box.IsValid())
                result["bounds"] = {{"lower", XYZ(box.min)}, {"upper", XYZ(box.max)}};
            result["probes"] = Json::array();
            for (auto const& region : scene.probeRegions)
            {
                auto g = scene.ProbeWorldGrid(region);
                result["probes"].push_back({{"node", scene.nodes[region.node].documentID},
                                            {"lower", XYZ(g.lower)},
                                            {"upper", XYZ(g.upper)},
                                            {"axes", {XYZ(g.axes[0]), XYZ(g.axes[1]), XYZ(g.axes[2])}},
                                            {"minLevel", region.minLevel}, {"maxLevel", region.maxLevel},
                                            {"visible", scene.ProbeVisible(region)}});
            }
            auto layout = scene.ProbeLayout();
            auto& field = scene.probes.field;
            auto base = ProbeBaseLayout(ProbeSettings(scene.probes, layout));
            result["probeField"] = {{"base", base.probes}, {"cells", base.cells}, {"tiles", base.tiles},
                                    {"counts", XYZ(layout.grid.ValidBounds() ? layout.grid.counts : uint3(0))},
                                    {"spacing", scene.probes.spacing}, {"baked", field ? field->probes.size() : 0},
                                    {"bricks", field ? field->bricks.size() : 0}};
            result["lightmap"] = scene.lightmap.field ? scene.lightmap.field->size : 0;
        }

        void Execute(const char* document, Json const& job, Json& result)
        {
            Keys(job, {"place", "attach", "excludeGI", "fitProbes", "play", "bake", "capture", "save"});
            bool save = job.value("save", false);
            BakeTargets targets;
            for (auto const& target : List(job, "bake"))
            {
                if (target == "probes")
                    targets.probes = true;
                else if (target == "reflections")
                    targets.reflections = true;
                else if (target == "lightmap")
                    targets.lightmap = true;
                else
                    throw std::runtime_error("Unknown bake target " + target.dump() + ".");
            }
            bool baking = targets.probes || targets.reflections || targets.lightmap;
            Require(!baking || save, "Set 'save' to true to persist a bake.");
            SceneData scene;
            SharedPtr<ProjectLibrary> library;
            String error;
            if (!LoadProjectDocument(document, scene, error, library, nullptr, std::atomic_bool{}))
                throw std::runtime_error(error.c_str());
            Require(bool(library), "Scene jobs require a project with an assetFolder.");
            DocumentHistory history;
            if (job.contains("place"))
            {
                history.Reset(scene);
                for (auto const& placement : List(job, "place"))
                    Place(scene, *library, history, placement);
            }
            if (job.contains("attach"))
            {
                // PlaceAt can add a parent to a multi-root model. Allocate its ID before binding scripts.
                history.Reset(scene);
                for (auto const& attachment : List(job, "attach"))
                    Attach(scene, *library, history, attachment);
            }
            for (auto const& key : List(job, "excludeGI"))
            {
                int node = FindNode(scene, key);
                bool matched = false;
                auto exclude = [&](auto& rows)
                {
                    for (auto& row : rows)
                        if (row.node == node)
                        {
                            row.contributeGI = false;
                            matched = true;
                        }
                };
                exclude(scene.instances);
                exclude(scene.lights);
                Require(matched, "GI exclusion requires a node with a mesh instance or light.");
            }
            PrepareBounds(scene);
            if (job.contains("fitProbes"))
            {
                auto const& fit = job.at("fitProbes");
                if (fit.is_array())
                    for (auto const& box : fit) Fit(scene, box);
                else
                    Fit(scene, fit);
                Require(ProbeBaseLayout(ProbeSettings(scene.probes, scene.ProbeLayout())).probes, "Invalid, hidden or oversized scene probe grid.");
            }
            // Edits must also work on machines with an earlier local bake.
            if (job.contains("place") || job.contains("excludeGI") || job.contains("fitProbes"))
                scene.DiscardStaleBakes();
            history.Reset(scene);
            SceneData world;
            if (job.contains("play"))
                Play(history.Current(), *library, job, world, result);
            SceneCapture capture;
            if (job.contains("capture"))
            {
                auto const& spec = job.at("capture");
                Keys(spec, {"path", "camera", "width", "height", "samples"});
                capture.path = Text(spec.at("path"));
                Require(capture.path.ends_with(".png") || capture.path.ends_with(".hdr"),
                        "Capture path must end in .png or .hdr.");
                Require(!scene.cameras.empty(), "Capture requires a scene camera.");
                if (spec.contains("camera"))
                {
                    int node = FindNode(scene, spec.at("camera"));
                    auto camera = std::ranges::find(scene.cameras, node, &SceneCamera::node);
                    Require(camera != scene.cameras.end(), "Selected node has no camera.");
                    capture.camera = int(camera - scene.cameras.begin());
                }
                if (spec.contains("width"))
                    capture.size.x = Count(spec.at("width"), 1, 8192);
                if (spec.contains("height"))
                    capture.size.y = Count(spec.at("height"), 1, 8192);
                if (spec.contains("samples"))
                    capture.samples = Count(spec.at("samples"), 1, 1u << 20);
                if (job.contains("play"))
                    capture.play = &world;
                result["capture"] = capture.path.c_str();
            }
            if (targets.probes)
                Require(std::ranges::any_of(scene.probeRegions, [&](auto& r) { return scene.ProbeVisible(r); }),
                        "No visible probe volume. Use 'fitProbes' to create one.");
            if (targets.reflections)
                Require(std::ranges::any_of(scene.components,
                                            [&](auto& c)
                                            {
                                                if (c.type != "ReflectionProbe")
                                                    return false;
                                                auto n = std::ranges::find(scene.nodes, c.owner, &Node::documentID);
                                                return n != scene.nodes.end() && n->visible;
                                            }),
                        "No visible ReflectionProbe component.");
            if (baking || !capture.path.empty())
            {
                if (!RunOffline(scene, library, targets, capture, error))
                    throw std::runtime_error(error.empty() ? "Offline rendering failed." : error.c_str());
                if (baking)
                    history.Reset(scene);
            }
            Report(scene, *library, result);
            if (save)
            {
                if (targets.probes)
                    Require(scene.ProbeGridMatches() && scene.MatchesProbeSource(*scene.probes.field),
                            "Baked probe field does not match the scene.");
                auto const& lm = scene.lightmap;
                if (targets.lightmap)
                    Require(lm.field && scene.MatchesLightmapSource(*lm.field, lm.sceneHash),
                            "Baked lightmap does not match the scene.");
                if (!SaveDocumentFile(document, history.Current(), error, scene.assetFolder))
                    throw std::runtime_error(error.c_str());
            }
            result["saved"] = save;
        }
    } // namespace

    int RunSceneJob(const char* document, const char* job)
    {
        Json result;
        try
        {
            std::ifstream input(std::filesystem::u8path(job), std::ios::binary);
            Require(input.good(), "Cannot open scene job.");
            Execute(document, Json::parse(input), result);
            result["ok"] = true;
        }
        catch (std::exception const& e)
        {
            result = {{"ok", false}, {"error", e.what()}};
            std::fprintf(stderr, "%s: %s\n", document, e.what());
        }
        std::printf("%s\n", result.dump(-1, ' ', false, Json::error_handler_t::replace).c_str());
        std::fflush(stdout);
        return result["ok"].get<bool>() ? 0 : 1;
    }
} // namespace Editor
